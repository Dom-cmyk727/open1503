// Included inside GpuRenderClient. This checks box-based interaction against the visible
// body list. It deliberately does not claim per-pixel verification of occlusion or alpha.
std::uint64_t pick_wrong_id = 0, pick_misses = 0, pick_overlaps = 0, pick_skipped = 0;
std::uint64_t pick_unconfirmed = 0, pick_unlinked = 0, pick_clipped = 0;
std::uint64_t pick_land = 0, pick_ship = 0, pick_linked = 0;

struct PickCandidate {
    sim::FigureId target;
    app::ScreenBox box;
    double depth;
    bool ship;
    bool scout;
    bool linked;
    const app::FigureLayer::PublishedFigure* pub = nullptr;
};
std::vector<PickCandidate> pick_candidates;

void probe_picking(sim::PlayerId local_player, const render::Rect& view,
                   std::span<const app::LiveFigureSnapshot> figs, const render::gpu::GpuStats& rs) {
    app::PointerFrame pf{};
    pf.scene = scene;
    pf.group = zoom_group;
    pf.map.x0 = static_cast<double>(view.x);
    pf.map.y0 = static_cast<double>(view.y);
    pf.map.scale = 1.0;
    pf.drawable_w = view.w;
    pf.drawable_h = view.h;
    app::LiveFigureSnapshot phantom;
    phantom.id = sim::FigureId{};
    phantom.kind = 1501u;
    phantom.is_ship = true;
    if (figures->hit_box(phantom, pf, cam_rot)) {
        ++pick_phantom_failures;
    }

    // Aggregate omission counts cannot identify which probe was affected. Record the
    // indeterminate frame separately, never as a successful click on an invisible body.
    if (rs.unit_bodies_omitted != 0u || zoom_group >= render::kGroups) {
        ++pick_unconfirmed;
        return;
    }
    auto ship_pixel_opaque = [&](const app::FigureLayer::PublishedFigure& p, double sx_px,
                                 double sy_px) -> bool {
        if (!p.is_ship) {
            return true;
        }
        if (zoom_group >= p.group_images.size() || !p.group_images[zoom_group] ||
            !p.group_frames[zoom_group] || p.group_images[zoom_group]->pixels.empty()) {
            return true;
        }
        const auto& fr = *p.group_frames[zoom_group];
        const auto& img = *p.group_images[zoom_group];
        render::UnitSprite at;
        at.x = p.x;
        at.y = p.y;
        at.z = p.z;
        const auto [a_x, a_y] = at.anchor(zoom_group, scene->lift);
        const int lx = static_cast<int>(std::floor(view.x + sx_px - (a_x - fr.anchor_x)));
        const int ly = static_cast<int>(std::floor(view.y + sy_px - (a_y - fr.anchor_y)));
        constexpr int kTol = 2;
        const int x0 = std::max(0, lx - kTol);
        const int y0 = std::max(0, ly - kTol);
        const int x1 = std::min(static_cast<int>(img.width) - 1, lx + kTol);
        const int y1 = std::min(static_cast<int>(img.height) - 1, ly + kTol);
        for (int yy = y0; yy <= y1; ++yy) {
            const std::size_t row =
                static_cast<std::size_t>(yy) * static_cast<std::size_t>(img.width);
            for (int xx = x0; xx <= x1; ++xx) {
                if (img.pixels[(row + static_cast<std::size_t>(xx)) * 4u + 3u] >= 32u) {
                    return true;
                }
            }
        }
        return false;
    };
    pick_candidates.clear();
    std::size_t next = 0;
    for (const auto& pub : figures->published_figures()) {
        // build_sprites preserves snapshot order but may discard invalid art.
        while (next < figs.size() && figs[next].id != pub.id) {
            ++next;
        }
        if (next == figs.size() || pub.cam_rot != cam_rot ||
            pub.publish_rev != figures->publish_revision()) {
            ++pick_phantom_failures;
            return;
        }
        const auto& src = figs[next++];
        const bool mule = !src.is_ship && src.kind == 718u;
        const bool scout = !src.is_ship &&
            (src.kind == 717u || mule || src.job == sim::kJobScoutPatrol);
        if (!src.is_ship && (src.owner != local_player ||
                             (!scout && src.job != sim::kJobSoldierPatrol))) {
            continue;
        }
        if (mule && !src.linked_scout) {
            ++pick_unlinked;
            continue;
        }
        // Reconstruct stepped-zoom bounds independently of hit_box/pick_published.
        const auto& frame = pub.group_frames[zoom_group];
        if (!frame || frame->width == 0u || frame->height == 0u) {
            ++pick_unconfirmed;
            continue;
        }
        render::UnitSprite body;
        body.x = pub.x;
        body.y = pub.y;
        body.z = pub.z;
        const auto [ax, ay] = body.anchor(zoom_group, scene->lift);
        app::ScreenBox box;
        box.x0 = static_cast<double>(ax) - frame->anchor_x - view.x;
        box.y0 = static_cast<double>(ay) - frame->anchor_y - view.y;
        box.x1 = box.x0 + frame->width;
        box.y1 = box.y0 + frame->height;
        if (box.x1 <= 0.0 || box.y1 <= 0.0 || box.x0 >= view.w || box.y0 >= view.h) {
            ++pick_clipped;
            if (figures->hit_box(src, pf, cam_rot)) {
                ++pick_phantom_failures;
            }
            continue;
        }
        if (pick_candidates.empty() &&
            figures->hit_box(src, pf, static_cast<std::uint8_t>((cam_rot + 1u) & 3u))) {
            ++pick_phantom_failures;
        }
        box.cx = std::floor((std::max(0.0, box.x0) + std::min<double>(view.w, box.x1)) * 0.5);
        box.cy = std::floor((std::max(0.0, box.y0) + std::min<double>(view.h, box.y1)) * 0.5);
        // Ships use alpha-tested pixel picking (U-05): click an actually visible opaque ship
        // pixel rather than a transparent AABB corner or mast gap.
        if (src.is_ship && !ship_pixel_opaque(pub, box.cx, box.cy)) {
            if (zoom_group < pub.group_images.size() && pub.group_images[zoom_group] &&
                !pub.group_images[zoom_group]->pixels.empty()) {
                const auto& img = *pub.group_images[zoom_group];
                bool found_opaque = false;
                double best_d2 = 1e30;
                double best_x = box.cx;
                double best_y = box.cy;
                const int lx0 = std::max(0, static_cast<int>(std::ceil(-box.x0)));
                const int ly0 = std::max(0, static_cast<int>(std::ceil(-box.y0)));
                const int lx1 =
                    std::min(static_cast<int>(img.width) - 1,
                             static_cast<int>(std::floor(static_cast<double>(view.w) - 1.0 - box.x0)));
                const int ly1 =
                    std::min(static_cast<int>(img.height) - 1,
                             static_cast<int>(std::floor(static_cast<double>(view.h) - 1.0 - box.y0)));
                for (int ly = ly0; ly <= ly1; ++ly) {
                    const std::size_t row =
                        static_cast<std::size_t>(ly) * static_cast<std::size_t>(img.width);
                    for (int lx = lx0; lx <= lx1; ++lx) {
                        if (img.pixels[(row + static_cast<std::size_t>(lx)) * 4u + 3u] >= 32u) {
                            const double sx = box.x0 + lx + 0.5;
                            const double sy = box.y0 + ly + 0.5;
                            if (sx < 0.0 || sx >= view.w || sy < 0.0 || sy >= view.h) {
                                continue;
                            }
                            const double dx = sx - box.cx;
                            const double dy = sy - box.cy;
                            const double d2 = dx * dx + dy * dy;
                            if (d2 < best_d2) {
                                best_d2 = d2;
                                best_x = sx;
                                best_y = sy;
                                found_opaque = true;
                            }
                        }
                    }
                }
                if (!found_opaque) {
                    ++pick_clipped;
                    continue;
                }
                box.cx = best_x;
                box.cy = best_y;
            }
        }
        pick_candidates.push_back({mule ? *src.linked_scout : src.id, box,
                                   static_cast<double>(pub.x) + pub.y, src.is_ship, scout, mule,
                                   &pub});
    }
    if (pick_candidates.empty()) {
        ++pick_skipped;
        return;
    }
    // Rotate the sample. Rank all overlapping boxes independently in one pass:
    // own land before ships, then greater depth, preserving first published on a tie.
    const auto& sampled = pick_candidates[pick_probes % pick_candidates.size()];
    const double x = sampled.box.cx, y = sampled.box.cy;
    constexpr double margin = 8.0;
    const PickCandidate* expected = nullptr;
    std::size_t overlaps = 0;
    for (const auto& c : pick_candidates) {
        if (x < c.box.x0 - margin || x > c.box.x1 + margin ||
            y < c.box.y0 - margin || y > c.box.y1 + margin) {
            continue;
        }
        if (c.ship && c.pub != nullptr && !ship_pixel_opaque(*c.pub, x, y)) {
            continue;
        }
        ++overlaps;
        if (!expected || (expected->ship && !c.ship) ||
            (expected->ship == c.ship && c.depth > expected->depth)) {
            expected = &c;
        }
    }
    ++pick_probes;
    pick_overlaps += overlaps > 1u ? 1u : 0u;
    bool is_ship = false, is_scout = false;
    const auto got = figures->pick_published(x, y, pf, local_player, cam_rot, &is_ship,
                                              &is_scout, margin);
    if (!expected || !got) {
        ++pick_misses;
    } else if (*got != expected->target || is_ship != expected->ship ||
               is_scout != expected->scout) {
        ++pick_wrong_id;
    } else {
        ++pick_hits;
        if (is_ship) {
            ++pick_ship;
        } else {
            ++pick_land;
            pick_linked += expected->linked ? 1u : 0u;
        }
    }
}

[[nodiscard]] std::string pick_diagnostics() const {
    return "pick_exact(wrong=" + std::to_string(pick_wrong_id) +
           " miss=" + std::to_string(pick_misses) + " overlap=" + std::to_string(pick_overlaps) +
           " no_candidate=" + std::to_string(pick_skipped) +
           " unconfirmed=" + std::to_string(pick_unconfirmed) +
           " offscreen=" + std::to_string(pick_clipped) +
           " unlinked=" + std::to_string(pick_unlinked) +
           " ship=" + std::to_string(pick_ship) + " land=" + std::to_string(pick_land) +
           " linked=" + std::to_string(pick_linked) + ")";
}
