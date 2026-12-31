// GPU frame compositor (`gpu.rs`). Same rules as the CPU path in
// `frame.rs` / `sea.rs` (spec: "Animation and layers").
// All positions are integer scene pixels; textures are read with
// textureLoad, never filtered, so cached chunks and sprites stay exact.

struct Frame {
    // Scene pixel of the target's top-left corner, and target size.
    view_origin: vec2<i32>,
    view_size: vec2<u32>,
    // Sea pattern size and animation steps (current, next).
    pattern_size: vec2<i32>,
    steps: vec2<u32>,
    // Fraction of the way to the next step (enhanced only), time in ms
    // modulo one hour, 1 = enhanced water.
    frac: f32,
    time_ms: f32,
    enhanced: u32,
    // Tile size of the zoom group and the sea-level raise in pixels.
    tile_w: f32,
    tile_h: f32,
    raise: f32,
    // 1 = ships sit in the enhanced water (ship_in_water; GpuFrame only).
    ship_water: f32,
    // 1 = water meets objects standing in it (object_in_water).
    objects_water: f32,
    // Wave simulation window (gpu_fluid.rs): origin in world cells, size,
    // 1 = active, cells per tile.
    fluid_origin: vec2<i32>,
    fluid_size: i32,
    fluid_on: u32,
    fluid_cpt: f32,
    // 1 = enhanced rivers are shaded by the flow lattice (river_flow_shade),
    // else the legacy shimmer; pixels per HEIGHT unit of the lift of the
    // zoom group (iso::RiverView::lambda, the river's own water plane).
    river_flow: f32,
    river_lambda: f32,
    // The weight of the simulated waves against the analytic ones, 0..1 (GpuLimits::
    // wave_fade_ms: 250 ms after a window switch, OQ-076); 1 = only the simulation.
    fluid_fade: f32,
    // UI-GHOST-2: active scene-pixel rectangle of the dynamic objects patch
    // (width <= 0 when inactive).
    patch_origin: vec2<i32>,
    patch_size: vec2<i32>,
    // First array layer of the pre-smoothed sea steps (0 = none: smooth here);
    // bit 31: SEA_SMOOTH_ORIGINAL.
    sea_smooth_layer: u32,
    river_time_ms: f32,
    // View-space world tile dimensions (0, 0 = unbounded); sea outside [0, world_size) is black.
    world_size: vec2<f32>,
    // Resample::direct: scene pixels per target pixel (1 = the target is the scene grid) and
    // the scene position of the target's corner from view_origin; view_size is the target's.
    grid_offset: vec2<f32>,
    grid_step: f32,
    _pad: f32,
}

@group(0) @binding(0) var<uniform> frame: Frame;
// Ground and water objects below the sea, composed in pass 1.
@group(0) @binding(1) var under_tex: texture_2d<f32>;
@group(0) @binding(2) var sea_sprite: texture_2d_array<f32>;
@group(0) @binding(3) var sea_filled: texture_2d_array<f32>;
// Terrain height seen at each view pixel (frame::TERRAIN_SCALE, 0xFFFF = none).
@group(0) @binding(4) var terrain_view: texture_2d<u32>;
// Wave simulation state (eta, u, v, foam), ring-buffer storage.
@group(0) @binding(5) var fluid_tex: texture_2d<f32>;
// Still-water depth per simulation cell (ring-buffer storage).
@group(0) @binding(6) var fluid_depth: texture_2d<f32>;
// The layer table and scalars of the river flow shading (iso::RiverParams;
// rivers.md 3.3). MAX_RIVER_LAYERS is iso::kMaxRiverLayers (a uniform array
// needs a compile-time size; a test compares the two).
const MAX_RIVER_LAYERS: u32 = 8u;
struct RiverLayer {
    scale: f32,
    period_ms: f32,
    amp: f32,
    // 1 = the amplitude follows the zoom group's wave detail.
    fades: f32,
    // 1 = a whitewater layer, lit by the surface slope.
    rapids: f32,
    _p0: f32,
    _p1: f32,
    _p2: f32,
}
struct CascadeMarker {
    path: vec4<f32>,
    shape: vec4<f32>,
}
struct RiverParams {
    count: u32,
    // iso::RiverQuality: 0 low, 1 medium, 2 high.
    quality: u32,
    // Below this weight of valid lattice texels a pixel keeps the legacy shimmer.
    min_valid: f32,
    rapids_base: f32,
    shear_from: f32,
    shear_to: f32,
    // iso::kLowTapGain.
    low_tap_gain: f32,
    _p0: f32,
    layers: array<RiverLayer, 8>,
    counts: vec4<u32>,
    cascades: array<CascadeMarker, 32>,
    plumes: array<CascadeMarker, 12>,
}
@group(0) @binding(7) var<uniform> river: RiverParams;
// Upright static object depth front offset at each view pixel (1/16 depth units, 0 = none).
@group(0) @binding(8) var obj_depth_view: texture_2d<u32>;
struct RiverDynamicField {
    origin: vec2<f32>,
    size: vec2<u32>,
    inv_cell: f32,
    pad0: f32,
    pad1: f32,
    pad2: f32,
    cells: array<vec4<f32>>,
}
@group(0) @binding(9) var<storage, read> river_dynamic: RiverDynamicField;

struct Chunk {
    origin: vec2<i32>,
    size: i32,
    // bit 0: ground, bit 1: objects, bit 2: water field, bit 3: terrain,
    // bit 4: object base plane (frame::Chunk::base), bit 5: river flow
    // lattice (bindings 6 to 8), bit 6: submerged plane (binding 9),
    // bits 8-15: the lattice stride in pixels
    flags: u32,
}

@group(1) @binding(0) var<uniform> chunk: Chunk;
@group(1) @binding(1) var ground_tex: texture_2d<f32>;
@group(1) @binding(2) var objects_tex: texture_2d<f32>;
@group(1) @binding(3) var field_tex: texture_2d<u32>;
@group(1) @binding(4) var terrain_chunk: texture_2d<u32>;
// Per object pixel: rows above the object's lowest pixel in its column
// (255 = none or no ground contact; Canvas::base).
@group(1) @binding(5) var base_tex: texture_2d<u32>;
// The baked river flow of the chunk (river::FlowPlane; rivers.md 3.3): texel
// (i, j) lies at chunk pixel (i, j) * stride. flow_uv (RGBA16Sint): xy = velocity
// along the tile axes in 1/4096 tiles/s, z = shear |grad u| in 1/32 1/s (packed
// into flow_uv so chunk_pl stays within the WebGPU core 16 sampled-texture limit);
// flow_aux: valid, turbulence, wake (0-255) and the river surface level in 1/2 HEIGHT units.
@group(1) @binding(6) var flow_uv: texture_2d<i32>;
@group(1) @binding(7) var flow_aux: texture_2d<u32>;
// frame::Chunk::submerged: 1 where the object pixel lies behind the sea plane
// (chunk flag bit 6).
@group(1) @binding(9) var submerged_tex: texture_2d<u32>;
// frame::Chunk::obj_depth: upright static object front offset (1/16 depth units; flag bit 7).
@group(1) @binding(10) var obj_depth_chunk: texture_2d<u32>;

// What one draw of a chunk shows (group 2, bound with a dynamic offset).
// kind 0: the chunk itself, at its own place. kind 1: a stand-in
// (frame.hpp, stand_in_spans): the chunk belongs to another zoom group and is
// drawn into the scene rectangle dst_min..dst_max of the group shown, each
// pixel taking the chunk pixel that holds its centre after scaling by
// num / den per axis (the tile size of the chunk's group over the one shown):
// floor((2 p + 1) num / (2 den)). The rectangle is exactly the part of the
// destination chunk that lies in this source chunk, so no pixel is drawn twice
// and none leaves the chunk. A stand-in has no river flow (the legacy look).
// The products stay below 2^31 up to scene coordinates of about 12 million
// pixels at the largest tile width (a map of 100,000 tiles).
// Larger maps: split the product per axis into integer and remainder parts, or
// take the centre in f32 per chunk (the CPU rule stand_in_source is the check).
struct Piece {
    dst_min: vec2<i32>,
    dst_max: vec2<i32>,
    num: vec2<i32>,
    den: vec2<i32>,
    kind: u32, // 0 native, 1 scaled stand-in, 2 open sea at native scale
    // How transparent the draw is, 0 (all records written before the field
    // existed: opaque) to 1: a chunk that just replaced its stand-in or the open
    // sea is drawn over it with this falling to 0 (GpuLimits::chunk_fade_ms).
    transparent: f32,
    _p1: u32,
    _p2: u32,
}
@group(2) @binding(1) var<uniform> piece: Piece;

fn floor_div(a: i32, b: i32) -> i32 {
    let q = a / b;
    return select(q, q - 1, q * b > a);
}

// iso::screen_tile: the tile position on the height-0 plane shown at scene
// point p (screen x = (y - x) tile_w / 2, y = (x + y) tile_h / 2; the
// original's handedness), same operations in the same order.
fn tile_pos(p: vec2<f32>) -> vec2<f32> {
    return vec2<f32>(p.y / frame.tile_h - p.x / frame.tile_w, p.y / frame.tile_h + p.x / frame.tile_w);
}

// The texel of the chunk's textures that scene pixel `px` shows.
fn chunk_local(px: vec2<i32>) -> vec2<i32> {
    if piece.kind == 0u {
        if frame.grid_step != 1.0 {
            return clamp(px - chunk.origin, vec2<i32>(0), vec2<i32>(chunk.size - 1));
        }
        return px - chunk.origin;
    }
    let src = vec2<i32>(
        floor_div((2 * px.x + 1) * piece.num.x, 2 * piece.den.x),
        floor_div((2 * px.y + 1) * piece.num.y, 2 * piece.den.y),
    );
    return src - chunk.origin;
}

// Scene pixel rectangle → clip space.
fn to_clip(p: vec2<f32>) -> vec4<f32> {
    let size = vec2<f32>(frame.view_size);
    var rel = p - vec2<f32>(frame.view_origin);
    if frame.grid_step != 1.0 {
        rel = (rel - frame.grid_offset) / frame.grid_step;
    }
    rel = rel / size;
    return vec4<f32>(rel.x * 2.0 - 1.0, 1.0 - rel.y * 2.0, 0.0, 1.0);
}

fn quad_corner(i: u32) -> vec2<f32> {
    // Two triangles: (0,0) (1,0) (0,1), (0,1) (1,0) (1,1).
    let c = array<vec2<f32>, 6>(
        vec2<f32>(0.0, 0.0), vec2<f32>(1.0, 0.0), vec2<f32>(0.0, 1.0),
        vec2<f32>(0.0, 1.0), vec2<f32>(1.0, 0.0), vec2<f32>(1.0, 1.0),
    );
    return c[i];
}

@vertex
fn chunk_vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4<f32> {
    var lo = vec2<f32>(chunk.origin);
    var size = select(vec2<f32>(f32(chunk.size)), vec2<f32>(frame.view_size),
                      (chunk.flags & 0x10000u) != 0u);
    if piece.kind != 0u {
        lo = vec2<f32>(piece.dst_min);
        size = vec2<f32>(piece.dst_max - piece.dst_min);
    }
    return to_clip(lo + quad_corner(i) * size);
}

// Scene pixel of a fragment.
fn scene_px(pos: vec4<f32>) -> vec2<i32> {
    return frame.view_origin + vec2<i32>(floor(grid_pos(pos.xy)));
}

// Position in the scene grid, from view_origin, of a target position.
fn grid_pos(p: vec2<f32>) -> vec2<f32> {
    if frame.grid_step == 1.0 {
        return p;
    }
    return frame.grid_offset + p * frame.grid_step;
}

// Resample::direct: the scene pixel `i` of the 2 x 2 around the target pixel's centre. Always
// neighbours: the water sprites are checkerboards, and samples further apart hit only their gaps
// in some pixels.
fn scene_sample(pos: vec4<f32>, i: i32) -> vec2<i32> {
    return frame.view_origin + vec2<i32>(floor(grid_pos(pos.xy) - vec2<f32>(0.5))) +
           vec2<i32>(i & 1, i >> 1u);
}

@fragment
fn ground_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    if (chunk.flags & 1u) == 0u {
        discard;
    }
    if frame.grid_step != 1.0 {
        var sum = vec3<f32>(0.0);
        for (var i = 0; i < 4; i = i + 1) {
            sum = sum + textureLoad(ground_tex, chunk_local(scene_sample(pos, i)), 0).rgb;
        }
        return vec4<f32>(sum * 0.25, 1.0 - piece.transparent);
    }
    let local = chunk_local(scene_px(pos));
    return vec4<f32>(textureLoad(ground_tex, local, 0).rgb, 1.0 - piece.transparent);
}

// Terrain height (flag bit 3) and static upright object front depth (flag bit 7) per chunk pixel.
struct TerrainOut {
    @location(0) terrain: vec4<u32>,
    @location(1) obj_depth: vec4<u32>,
}

@fragment
fn terrain_fs(@builtin(position) pos: vec4<f32>) -> TerrainOut {
    // A chunk fading in shows the terrain/depth of what it replaces until half-way.
    let has_t = (chunk.flags & 8u) != 0u;
    let has_d = (chunk.flags & 128u) != 0u;
    if (!has_t && !has_d) || piece.transparent > 0.5 {
        discard;
    }
    let local = chunk_local(scene_px(pos));
    var th = 0xFFFFu;
    if has_t {
        th = textureLoad(terrain_chunk, local, 0).r;
    }
    var od = 0u;
    if has_d {
        od = textureLoad(obj_depth_chunk, local, 0).r;
    }
    return TerrainOut(vec4<u32>(th, 0u, 0u, 0u), vec4<u32>(od, 0u, 0u, 0u));
}

fn in_patch_rect(px: vec2<i32>) -> bool {
    return frame.patch_size.x > 0 && px.x >= frame.patch_origin.x && px.y >= frame.patch_origin.y &&
           px.x < frame.patch_origin.x + frame.patch_size.x &&
           px.y < frame.patch_origin.y + frame.patch_size.y;
}

@fragment
fn objects_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    if (chunk.flags & 2u) == 0u {
        discard;
    }
    let px = scene_px(pos);
    if piece.kind == 0u && in_patch_rect(px) {
        discard;
    }
    let local = chunk_local(px);
    var c: vec4<f32>;
    if frame.grid_step != 1.0 {
        var sum = vec4<f32>(0.0);
        for (var i = 0; i < 4; i = i + 1) {
            sum = sum + premul(textureLoad(objects_tex, chunk_local(scene_sample(pos, i)), 0));
        }
        c = unpremultiply(sum * 0.25);
    } else {
        c = textureLoad(objects_tex, local, 0);
    }
    if c.a == 0.0 {
        discard;
    }
    // Direct viewport objects target uses premultiplied Porter-Duff over; recover straight RGB.
    if (chunk.flags & 0x10000u) != 0u {
        c = vec4<f32>(min(c.rgb / c.a, vec3<f32>(1.0)), c.a);
    }
    if frame.enhanced != 0u && frame.objects_water != 0.0 && (chunk.flags & 16u) != 0u {
        let b = textureLoad(base_tex, local, 0).r;
        let w = shade_object_in_water(c, local, px, pos, b, piece.kind != 0u, f32(piece.den.y),
                                      f32(piece.num.y));
        if frame.fluid_fade > 0.0 && frame.fluid_fade < 1.0 && w.a < c.a &&
           (chunk.flags & 4u) != 0u && (textureLoad(field_tex, local, 0).a & 2u) != 0u {
            // The analytic river leaves the sprite opaque. Only the simulated
            // endpoint exposes water behind it. Compositing over the already
            // faded sea here would incorrectly apply the transition twice.
            let behind = sea_shade(pos, true).rgb;
            let rgb = (w.rgb * w.a + behind * (c.a - w.a)) / c.a;
            return vec4<f32>(rgb, c.a * (1.0 - piece.transparent));
        }
        return vec4<f32>(w.rgb, w.a * (1.0 - piece.transparent));
    }
    return vec4<f32>(c.rgb, c.a * (1.0 - piece.transparent));
}

// ---- Water against objects (enhanced water only; not in the original) ----
// Objects standing in water (rocks, cliffs, piers) were drawn over the water
// like pictures, the water seemingly floating under them (owner, 2026-10-18).
// Per object pixel the base plane gives its height above the object's lowest
// pixel in that column; the water field at that lowest pixel gives the water
// depth there. Pixels below the water level sink in (tinted and faded into
// the water drawn underneath), a broken foam line marks the contact at the
// sea, not on rivers (owner: foam only at the sea). Tuning values, not
// evidence.
const OBJ_MAX_DEPTH: f32 = 6.0;
const OBJ_FADE: f32 = 2.5;
const OBJ_FOAM: f32 = 1.2;

// Invert depth::Target::obj_depth at the fragment, using the same fixed-row
// depth slope as depth::params. A bank rock's visible toe can be in the
// current even when the bottom of that entire sprite column is on land.
fn river_object_height(local: vec2<i32>, b: u32) -> f32 {
    let front = textureLoad(obj_depth_chunk, local, 0).r;
    let terrain = textureLoad(terrain_chunk, local, 0).r;
    if terrain == 0xFFFFu {
        return -1.0;
    }
    if front == 0u {
        // Zero also represents a quantised tie with terrain along a cut
        // sprite. Infer contact only if the column's foot was clipped away.
        // Intact decks and feet outside this chunk keep their own waterline.
        let ch_h = select(chunk.size, i32(frame.view_size.y), (chunk.flags & 0x10000u) != 0u);
        let foot = local + vec2<i32>(0, i32(b));
        if foot.y >= ch_h || textureLoad(base_tex, foot, 0).r == 0u {
            return -1.0;
        }
    }
    let slope = 2.0 * 15.50777765824 * frame.river_lambda / frame.tile_h + 0.49696304128;
    return f32(terrain) / 64.0 + f32(front) / (16.0 * slope);
}

fn shade_object_in_water(c: vec4<f32>, local: vec2<i32>, px: vec2<i32>, pos: vec4<f32>,
                         b: u32, scaled: bool, den_y: f32, num_y: f32) -> vec4<f32> {
    if b >= 255u {
        return c;
    }
    let simulated = frame.fluid_on != 0u || river_dynamic.size.x != 0u;
    if !simulated || frame.fluid_fade <= 0.0 {
        return water_contact(c, local, px, pos, b, scaled, den_y, num_y, false);
    }
    let live = water_contact(c, local, px, pos, b, scaled, den_y, num_y, true);
    if frame.fluid_fade >= 1.0 {
        return live;
    }
    // The object pass follows the sea pass. Fade both on the same clock,
    // interpolating premultiplied colours as the waterline uncovers the bed.
    let dry = water_contact(c, local, px, pos, b, scaled, den_y, num_y, false);
    let alpha = mix(dry.a, live.a, frame.fluid_fade);
    let colour = mix(dry.rgb * dry.a, live.rgb * live.a, frame.fluid_fade);
    return vec4<f32>(colour / max(alpha, 0.00001), alpha);
}

fn water_contact(c: vec4<f32>, local: vec2<i32>, px: vec2<i32>, pos: vec4<f32>,
                 b: u32, scaled: bool, den_y: f32, num_y: f32, simulated: bool) -> vec4<f32> {
    // Rows above the object's lowest pixel, in pixels of the group shown (a
    // stand-in's base plane counts the rows of its own group).
    var bs = f32(b);
    if scaled {
        bs = bs * den_y / num_y;
    }
    let ch_h = select(chunk.size, i32(frame.view_size.y), (chunk.flags & 0x10000u) != 0u);
    let foot = vec2<i32>(local.x, min(local.y + i32(b), ch_h - 1));
    var cover = 255u;
    var depth = 255u;
    var flags = 1u;
    var height = -1.0;
    let resolved = simulated && frame.river_flow != 0.0 && (chunk.flags & 32u) != 0u && !scaled;
    if (chunk.flags & 4u) != 0u {
        var f = textureLoad(field_tex, foot, 0);
        // The analytic river compositor uses the original sprite opacity on
        // both CPU and GPU. Submergence follows the live water surface.
        if !simulated && (textureLoad(field_tex, local, 0).a & 2u) != 0u {
            return c;
        }
        if resolved {
            let here = textureLoad(field_tex, local, 0);
            if (here.a & 2u) != 0u && here.r > 0u && f32(here.b) > DEPTH_BIAS {
                // Edited patches temporarily replace the static object plane.
                // Retain the column-foot fallback until their chunks rebuild.
                if (chunk.flags & 136u) == 136u && !in_patch_rect(px) {
                    height = river_object_height(local, b);
                    if height >= 0.0 {
                        f = here;
                    }
                }
            } else if (f.a & 2u) != 0u {
                return c;
            }
        }
        cover = f.r;
        depth = f.b;
        flags = f.a;
    }
    if cover == 0u {
        return c;
    }
    let sd = (f32(depth) - DEPTH_BIAS) / DEPTH_SCALE;
    if sd <= 0.0 {
        return c;
    }
    let s = frame.tile_h / 42.0;
    let t = frame.time_ms;
    let fx = f32(px.x);
    // Water level above the foot in pixels (HEIGHT units x lift).
    var level = min(sd, OBJ_MAX_DEPTH) * frame.raise / 32.0;
    var ripple = s * (0.4 * sin(fx * 0.35 / s + t * 0.0021) + 0.25 * sin(fx * 0.9 / s - t * 0.0033));
    var current = vec2<f32>(0.0);
    var wash = 0.0;
    if (flags & 2u) != 0u && resolved && (height >= 0.0 || bs <= frame.tile_h) {
        var flow = flow_at(select(foot, local, height >= 0.0));
        if height >= 0.0 {
            // Inside a solid core there is no velocity sample. The local
            // water field still gives a depth relative to the terrain.
            let terrain = f32(textureLoad(terrain_chunk, local, 0).r) / 64.0;
            let surface = select(terrain + sd, flow.level, flow.valid >= river.min_valid);
            level = (surface - height) * frame.river_lambda;
            bs = 0.0;
        }
        if level - bs < -6.0 * s {
            return c;
        }
        ripple = 0.0;
        if flow.valid >= river.min_valid {
            let water_y = f32(px.y) + bs - level + frame.river_lambda * flow.level;
            let tile = tile_pos(vec2<f32>(fx, water_y));
            var motion = river_motion(tile);
            // In a solid cell the velocity is zero by construction. The
            // free surface on the exposed side still laps up this face.
            if height >= 0.0 && length(flow.v) < 0.065 && river_dynamic.size.x != 0u {
                let edge = river_motion(tile + vec2<f32>(0.16));
                motion = mix(motion, edge, 0.7 * (1.0 - sstep(0.0, 0.065, length(flow.v))));
            }
            flow.v += motion.xy;
            current = river_current_detail(tile, flow, frame.river_time_ms, river.quality == 2u);
            let wave = river_lapping(tile, flow, frame.river_time_ms);
            ripple = 25.0 * frame.river_lambda * motion.z +
                     s * (wave + clamp(13.0 * (current.x + current.y), -1.0, 1.0));
            if height >= 0.0 {
                wash = (0.62 + 0.38 * sstep(0.01, 0.14, length(flow.v))) *
                       (0.48 + 0.34 * sstep(-1.0, 1.0, wave) + 0.18 * flow.turb);
                // Keep a damp face above the meniscus. Cap run-up on a
                // vertical wall so a wave cannot brighten the whole ledge.
                ripple = clamp(ripple + 0.45 * s * wash, -1.15 * s, 1.15 * s);
            }
        }
    }
    let d = level + ripple - bs;
    var rgb = c.rgb;
    var a = c.a;
    if d > 0.0 {
        let k = 1.0 - exp(-d / (OBJ_FADE * s));
        let water = textureLoad(under_tex, vec2<i32>(floor(pos.xy)), 0).rgb;
        rgb = mix(rgb, water * 0.85, 0.55 * k);
        a = a * (1.0 - 0.9 * k);
    }
    if (flags & 2u) != 0u && resolved {
        // Darken the damp rim above the surface. Tighten meniscus band so close-up 2x water-to-rock
        // contact edges stay crisp against rock sprites rather than looking blocky.
        let damp = sstep(-4.2 * s, -0.9 * s, d) * (1.0 - sstep(0.0, 1.25 * s, d));
        let contact = (1.0 - sstep(0.0, max(0.55, 1.05 * s), abs(d - 0.16 * s))) *
                      sstep(-1.25 * s, -0.35 * s, level - bs);
        rgb *= 1.0 - 0.18 * damp;
        // A broken meniscus rides the same disturbance as the adjacent bank.
        let shine = clamp(0.90 + 2.4 * current.x - 1.5 * current.y, 0.4, 1.0);
        rgb = mix(rgb, vec3<f32>(0.66, 0.91, 0.94), 0.78 * wash * contact * shine);
        if d > 0.0 {
            let immersed = sstep(0.0, 2.8 * s, d);
            rgb *= mix(vec3<f32>(1.0), vec3<f32>(0.58, 0.83, 0.96), immersed);
        }
    }
    if (flags & 2u) == 0u {
        let fw = 1.0 - sstep(0.0, OBJ_FOAM * s, abs(d - 0.3 * s));
        let n = noise3(fx * 0.5 / s, f32(px.y) * 0.25 / s + t * 0.0012, t * 0.0021);
        let foam = fw * sstep(0.3, 0.7, n);
        rgb = mix(rgb, vec3<f32>(0.90, 0.95, 0.98), 0.7 * foam);
        a = max(a, 0.8 * foam * c.a);
    }
    return vec4<f32>(rgb, a);
}

// ---- Enhanced waves: port of iso::wave_shade (not original, opt-in) ----

fn hash3(x: i32, y: i32, z: i32) -> f32 {
    var h = (bitcast<u32>(x) * 0x8DA6B343u) ^ (bitcast<u32>(y) * 0xD8163841u)
        ^ (bitcast<u32>(z) * 0xCB1AB31Fu);
    h = h ^ (h >> 13u);
    h = h * 0x5BD1E995u;
    h = h ^ (h >> 15u);
    return f32(h & 0x00FFFFFFu) / 16777216.0;
}

fn noise3(x: f32, y: f32, z: f32) -> f32 {
    let f = floor(vec3<f32>(x, y, z));
    let i = vec3<i32>(f);
    let t = vec3<f32>(x, y, z) - f;
    let u = t * t * (3.0 - 2.0 * t);
    // Bit-exact vectorized 2-pass vec4<u32> lattice hash (replaces 8 scalar hash3 chains).
    let ix0 = bitcast<u32>(i.x) * 0x8DA6B343u;
    let ix1 = bitcast<u32>(i.x + 1) * 0x8DA6B343u;
    let iy0 = bitcast<u32>(i.y) * 0xD8163841u;
    let iy1 = bitcast<u32>(i.y + 1) * 0xD8163841u;
    let iz0 = bitcast<u32>(i.z) * 0xCB1AB31Fu;
    let iz1 = bitcast<u32>(i.z + 1) * 0xCB1AB31Fu;
    let xy = vec4<u32>(ix0 ^ iy0, ix1 ^ iy0, ix0 ^ iy1, ix1 ^ iy1);
    var h0 = xy ^ vec4<u32>(iz0);
    h0 = (h0 ^ (h0 >> vec4<u32>(13u))) * 0x5BD1E995u;
    h0 = (h0 ^ (h0 >> vec4<u32>(15u))) & vec4<u32>(0x00FFFFFFu);
    var h1 = xy ^ vec4<u32>(iz1);
    h1 = (h1 ^ (h1 >> vec4<u32>(13u))) * 0x5BD1E995u;
    h1 = (h1 ^ (h1 >> vec4<u32>(15u))) & vec4<u32>(0x00FFFFFFu);
    let c0 = vec4<f32>(h0) * (1.0 / 16777216.0);
    let c1 = vec4<f32>(h1) * (1.0 / 16777216.0);
    let r0 = mix(c0.xz, c0.yw, u.x);
    let r1 = mix(c1.xz, c1.yw, u.x);
    return mix(mix(r0.x, r0.y, u.y), mix(r1.x, r1.y, u.y), u.z);
}

// 0 below a, 1 above b, smooth in between (also for a > b).
fn sstep(a: f32, b: f32, x: f32) -> f32 {
    let t = clamp((x - a) / (b - a), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Waves::DEFAULT (iso.rs)
const SURF_ZONE: f32 = 4.0;
const SHOAL_DEPTH: f32 = 12.0;
const BREAK_DEPTH: f32 = 4.0;
const SWASH_DEPTH: f32 = 1.5;
const SWELL_DIR: vec2<f32> = vec2<f32>(0.96, 0.28);
const SURF_WAVELENGTH: f32 = 1.8;
const TINT_DEPTH: f32 = 8.0;
const WAVELENGTH: f32 = 2.6;
const PERIOD_MS: f32 = 3400.0;
const SWELL: f32 = 0.07;
const SHALLOW_TINT: f32 = 0.3;
const SHALLOW_COLOUR: vec3<f32> = vec3<f32>(0.36, 0.74, 0.76);
const DEEP_FROM: f32 = 4.0;
const DEEP_TO: f32 = 14.0;
// sea::SHORE_SCALE, sea::DEPTH_SCALE
const SHORE_SCALE: f32 = 32.0;
const DEPTH_SCALE: f32 = 4.0;
const DEPTH_BIAS: f32 = 128.0;
const SHORE_EDGE: f32 = 0.35;

// iso::wave_shade (profile)
fn profile(u: f32) -> f32 {
    let d = u - 0.9;
    if d < 0.0 {
        return exp(-(d / 0.3) * (d / 0.3));
    }
    return exp(-(d / 0.05) * (d / 0.05));
}

// iso::wave_shade crest: (height, slope, foam line, trail) at a phase.
fn crest(phase: f32) -> vec4<f32> {
    let u = phase - floor(phase);
    let height = profile(u);
    let slope = (profile(min(u + 0.01, 1.0)) - profile(max(u - 0.01, 0.0))) * 2.5;
    let dl = (u - 0.9) / 0.035;
    let line = exp(-dl * dl);
    let trail = exp(-max(0.9 - u, 0.0) * 14.0);
    return vec4<f32>(height, slope, line, trail);
}

// iso::wave_shade: (light, foam, tint).
fn wave_shade(dist: f32, depth: f32, beach_slope: f32, w: vec2<f32>, t: f32, detail: f32) -> vec3<f32> {
    let s1 = noise3(w.x * 0.22 + t * 0.00011, w.y * 0.22 - t * 0.00004, t * 0.00006);
    let s2 = noise3(w.x * 0.55 - t * 0.00019, w.y * 0.55 + t * 0.00013, t * 0.00011);
    var light = SWELL * 2.0 * (0.65 * s1 + 0.35 * s2 - 0.5);
    var foam = 0.0;
    let near = sstep(SURF_ZONE, SURF_ZONE * 0.5, dist);
    if near > 0.0 {
        let bend = surf_bend(w, t);
        let along = -dot(w, SWELL_DIR);
        let swell_phase = along / WAVELENGTH + surf_time(w, t) + bend;
        let sp = surf_phase(dist, w, t);
        let a = wave_height(floor(sp - 0.4), w);
        let ws = sstep(SURF_ZONE * 0.9, SURF_ZONE * 0.35, dist);
        let c = crest(swell_phase) * (1.0 - ws) + crest(sp) * ws * (0.3 + 0.7 * a);
        let height = c.x;
        let slope = c.y;
        let line = c.z;
        let trail = c.w;
        let segment = 0.55 + 0.45 * sstep(0.3, 0.7, noise3(w.x * 0.25 + 3.1, w.y * 0.25, t * 0.00005));
        let db = BREAK_DEPTH * (1.0 - ws) + ws * max(a * WAVE_HEIGHT / BREAKER_INDEX, 1.5);
        let shoal = sstep(SHOAL_DEPTH, db, depth);
        let breaking = sstep(db * 1.4, db * 0.7, depth);
        let bore = 1.0 - 0.7 * sstep(db * 0.7, 0.3, depth);
        let amp = near * segment * (0.35 + 0.65 * shoal) * (1.0 - 0.5 * breaking);
        light += amp * (0.10 * slope + 0.10 * height);
        let fine = noise3(w.x * 2.0, w.y * 2.0, t * 0.0009);
        let mottle = 0.55 + detail * (fine - 0.55);
        if breaking > 0.0 {
            let pieces = sstep(0.35, 0.6, noise3(w.x * 0.5 + 9.0, w.y * 0.5, t * 0.00007));
            let surge = breaking * bore * pieces;
            foam = surge * near * segment * max(0.8 * line, 0.3 * trail * sstep(0.25, 0.7, mottle));
        }
        if depth < SWASH_DEPTH + 1.0 {
            let sw = swash(dist, beach_slope, w, t);
            let wet = depth + sw.x;
            let impact = sstep(0.0, 0.06, sw.y) * exp(-sw.y * 3.0) * (0.35 + 0.65 * sw.z);
            let sheet = sstep(2.6, 0.0, wet) * sstep(-0.4, 0.3, wet);
            let froth = sstep(0.2, 0.75, mottle);
            foam = max(foam, impact * sheet * (0.35 + 0.6 * froth));
        }
    }
    let tint = SHALLOW_TINT * sstep(TINT_DEPTH, 0.0, depth);
    return vec3<f32>(light, clamp(foam, 0.0, 1.0), tint);
}

// iso::river_shade
// iso::river_shade (kRapidsFrom, kRapidsFull: rapids where the river
// surface falls steeply).
fn river_shade(w: vec2<f32>, depth: f32, slope: f32, t: f32) -> vec3<f32> {
    let a = noise3(w.x * 1.1 + t * 0.00025, w.y * 1.1 + t * 0.00018, t * 0.0002);
    let b = noise3(w.x * 2.7 - t * 0.0003, w.y * 2.7 + t * 0.00022, t * 0.00035);
    var light = 0.07 * (0.6 * a + 0.4 * b - 0.5) * 2.0;
    let r = sstep(5.0, 14.0, slope);
    if r > 0.0 {
        // No foam on rivers (owner, 2026-10-18): a faster shimmer instead.
        let s = noise3(w.x * 3.1 + t * 0.0013, w.y * 3.1 + t * 0.0011, t * 0.0009);
        let u = noise3(w.x * 7.3 - t * 0.0021, w.y * 7.3 + t * 0.0017, t * 0.0016);
        light += r * (0.05 + 0.16 * (0.6 * s + 0.4 * u - 0.5));
    }
    return vec3<f32>(light, 0.0, 0.15 * sstep(4.0, 0.0, depth));
}

// ---- River flow shading: port of iso::river_flow_shade / river::flow_at ----
// The same operations in the same order as the CPU twin (rivers.md 8).

struct FlowSample {
    v: vec2<f32>,
    turb: f32,
    wake: f32,
    level: f32,
    valid: f32,
    shear: f32,
}

// river::flow_at: valid-weighted bilinear read of the four texels around the
// centre of chunk pixel `local`.
fn flow_at(local: vec2<i32>) -> FlowSample {
    var out = FlowSample(vec2<f32>(0.0), 0.0, 0.0, 0.0, 0.0, 0.0);
    let stride = f32((chunk.flags >> 8u) & 0xFFu);
    let fx_off = select(0.0, f32((chunk.flags >> 17u) & 63u), (chunk.flags & 0x10000u) != 0u);
    let fy_off = select(0.0, f32((chunk.flags >> 23u) & 63u), (chunk.flags & 0x10000u) != 0u);
    let fx = (f32(local.x) + fx_off + 0.5) / stride;
    let fy = (f32(local.y) + fy_off + 0.5) / stride;
    let flx = floor(fx);
    let fly = floor(fy);
    let dims = vec2<f32>(textureDimensions(flow_uv));
    if !(flx >= 0.0) || !(fly >= 0.0) || flx + 1.0 >= dims.x || fly + 1.0 >= dims.y {
        return out;
    }
    let i0 = vec2<i32>(i32(flx), i32(fly));
    let a = fx - flx;
    let b = fy - fly;
    var sum = 0.0;
    var ux = 0.0;
    var uy = 0.0;
    var turb = 0.0;
    var wake = 0.0;
    var level = 0.0;
    var shear = 0.0;
    for (var dy = 0; dy < 2; dy++) {
        for (var dx = 0; dx < 2; dx++) {
            let t = i0 + vec2<i32>(dx, dy);
            let aux = textureLoad(flow_aux, t, 0);
            let uv = textureLoad(flow_uv, t, 0);
            let sh = u32(max(uv.z, 0));
            let v = f32(aux.r) / 255.0;
            let wx = select(1.0 - a, a, dx != 0);
            let wy = select(1.0 - b, b, dy != 0);
            let w = wx * wy * v;
            sum += w;
            ux += w * f32(uv.x) / 4096.0;
            uy += w * f32(uv.y) / 4096.0;
            turb += w * f32(aux.g) / 255.0;
            wake += w * f32(aux.b) / 255.0;
            level += w * f32(aux.a) * 0.5;
            shear += w * f32(sh) * 0.03125;
        }
    }
    out.valid = sum;
    if !(sum > 0.0) {
        return out;
    }
    out.v = vec2<f32>(ux / sum, uy / sum);
    out.turb = turb / sum;
    out.wake = wake / sum;
    out.level = level / sum;
    out.shear = shear / sum;
    return out;
}

// iso::flow_psi
fn flow_psi(x: vec2<f32>) -> f32 {
    return 0.5 * noise3(0.13 * x.x, 0.13 * x.y, 3.0);
}

// iso::flow_phases for phase k, and the centred noise at its coordinate:
// (weight, noise).
fn flow_phase_noise(x: vec2<f32>, u: vec2<f32>, t: f32, layer: RiverLayer, psi: f32, k: f32) -> vec2<f32> {
    let seconds = layer.period_ms * 0.001;
    var phi = t / layer.period_ms + psi + 0.5 * k;
    phi = phi - floor(phi);
    let w = 1.0 - abs(2.0 * phi - 1.0);
    let cx = x.x - u.x * seconds * phi;
    let cy = x.y - u.y * seconds * phi;
    let n = noise3(cx * layer.scale + k * 13.37, cy * layer.scale + k * 7.91, 0.5) - 0.5;
    return vec2<f32>(w, n);
}

// The variance-preserving blend of the two phases (E18) of one layer.
fn flow_layer_field(x: vec2<f32>, u: vec2<f32>, t: f32, layer: RiverLayer, psi: f32) -> f32 {
    let p0 = flow_phase_noise(x, u, t, layer, psi, 0.0);
    let p1 = flow_phase_noise(x, u, t, layer, psi, 1.0);
    let norm = sqrt(p0.x * p0.x + p1.x * p1.x);
    return (p0.x * p0.y + p1.x * p1.y) / norm;
}

// Surface slopes in the downstream and cross-stream directions. Wake marks
// standing crests. Turbulence carries alternating small eddies downstream.
// Evaluate the waves on fixed tile axes, with local velocity affecting only
// the bounded two-second displacement and the orientation of the output slope.
fn river_eddy_slope(p: vec2<f32>, fine: bool) -> vec2<f32> {
    let angle = 6.2831853;
    let a = cos(angle * fract(2.40 * p.x + 0.85 * p.y));
    let b = cos(angle * fract(1.05 * p.x - 2.15 * p.y));
    var slope = a * vec2<f32>(0.032, 0.011) + b * vec2<f32>(0.012, -0.024);
    if fine {
        let c = cos(angle * fract(5.10 * p.x + 1.50 * p.y));
        slope += c * vec2<f32>(0.012, 0.004);
    }
    return slope;
}

fn river_current_detail(x: vec2<f32>, f: FlowSample, t: f32, fine: bool) -> vec2<f32> {
    let speed = length(f.v);
    if f.turb + f.wake <= 0.0 || speed <= 0.035 {
        return vec2<f32>(0.0);
    }
    let dir = f.v / speed;
    let gain = sstep(0.035, 0.28, speed);
    let angle = 6.2831853;
    var normal = vec2<f32>(0.0);
    if f.wake > 0.0 {
        let bend = sin(angle * fract(0.53 * x.yx));
        let standing = cos(angle * fract(1.65 * x + 0.16 * bend));
        normal += 0.050 * f.wake * dir * dir * standing;
    }
    if f.turb > 0.0 {
        let age = (t % 2000.0) * 0.001;
        var eddy = river_eddy_slope(x - f.v * age, fine);
        if age < 0.28 {
            let older = river_eddy_slope(x - f.v * (age + 2.0), fine);
            let blend = sstep(0.0, 0.28, age);
            eddy = older + (eddy - older) * blend;
        }
        normal += f.turb * eddy;
    }
    return gain * vec2<f32>(dot(normal, dir), dot(normal, vec2<f32>(-dir.y, dir.x)));
}

// Short wave packets crossing a waterline. Evaluate both sides of the
// current instant in tile space so changing velocity never jumps the phase.
fn river_lapping(p: vec2<f32>, f: FlowSample, t: f32) -> f32 {
    let speed = length(f.v);
    let age = fract(t / 800.0);
    let k = i32(floor(t / 800.0));
    let a = 4.5 * (p - f.v * (0.8 * age));
    let b = a + 3.6 * f.v;
    let wave = mix(g_noise3_at(a.x, a.y, k), g_noise3_at(b.x, b.y, (k + 1) % 4500), age);
    let power = sstep(0.005, 0.12, speed + 0.06 * f.shear) * (1.0 + min(0.8, f.turb + f.wake));
    return (wave - 0.5) * 4.6 * power;
}

// Query the already composed terrain and object depth, including the
// neighbouring chunk. Use the same height conversion as river_object_height.
// A canopy well above the water isn't a submerged obstacle.
fn river_wall(xy: vec2<i32>, surface: f32) -> vec2<f32> {
    let h = textureLoad(terrain_view, xy, 0).r;
    if h == 0xFFFFu {
        return vec2<f32>(0.0);
    }
    let bed = f32(h) / 64.0 - surface;
    let front = textureLoad(obj_depth_view, xy, 0).r;
    let slope = 2.0 * 15.50777765824 * frame.river_lambda / frame.tile_h + 0.49696304128;
    let top = bed + f32(front) / (16.0 * slope);
    let stone = sstep(-1.5, 0.75, top) * (1.0 - sstep(10.0, 18.0, top));
    return vec2<f32>(sstep(-5.0, 3.0, bed), select(0.0, stone, front != 0u));
}

// A short parcel of aerated water, stretched by the local velocity and
// curled to either side in the lee.
fn river_streak(p: vec2<f32>, dir: vec2<f32>, curl: f32, k: i32) -> f32 {
    let cell = vec2<i32>(floor(p));
    let side = vec2<f32>(-dir.y, dir.x);
    var streak = 0.0;
    for (var y = -1; y <= 1; y++) {
        for (var x = -1; x <= 1; x++) {
            let at = cell + vec2<i32>(x, y);
            let seed = hash3(at.x, at.y, k);
            let offset = 0.19 + 0.62 * vec2<f32>(seed, fract(seed * 71.3));
            let d = p - vec2<f32>(at) - offset;
            let along = dot(d, dir);
            let bend = (fract(33.2 * seed) - 0.5) * (0.5 + 2.2 * curl);
            let cross = dot(d, side) + bend * along * along;
            let length_weight = 1.0 - sstep(0.08, 0.48 + 0.30 * seed, abs(along));
            let line = 1.0 - sstep(0.01, 0.13, abs(cross));
            streak = max(streak, line * length_weight * (0.44 + 0.56 * seed));
        }
    }
    return streak;
}

// The upstream face compresses the current, the sides carry the bypass
// jets. Only the solved wake transports the disturbance far downstream.
fn river_contact_light(water: vec3<f32>, xy: vec2<i32>, tile: vec2<f32>,
                       f: FlowSample, depth: f32, t: f32) -> vec3<f32> {
    let speed = length(f.v);
    let dir = f.v / max(0.024, speed);
    let moving = sstep(0.005, 0.085, speed);
    let wake = sstep(0.025, 0.47, f.wake);
    let last = vec2<i32>(frame.view_size) - 1;
    let scale = frame.tile_h / 42.0;
    let wave = river_lapping(tile, f, t);
    var normal = vec2<f32>(0.0);
    var weight = vec2<f32>(0.0);
    for (var i = 0; i < 8; i++) {
        let angle = f32(i) * 0.78539816;
        let radial = vec2<f32>(cos(angle), sin(angle));
        let axis = vec2<f32>(1.35, 0.85) * radial * scale;
        let near = xy + vec2<i32>(round(axis * 3.4));
        let far = xy + vec2<i32>(round(axis * 8.4));
        let hit = river_wall(clamp(near, vec2<i32>(0), last), f.level) +
                  0.50 * river_wall(clamp(far, vec2<i32>(0), last), f.level);
        normal += radial * max(hit.x, hit.y);
        weight += hit;
    }
    let shallow = 1.0 - sstep(0.0, 3.2, depth + 0.42 * wave);
    let shore = shallow * sstep(0.0, 4.5, weight.x);
    let wall = max(shore, min(1.0, weight.y / 5.6));
    let rock = sstep(0.0, 3.1, weight.y);
    if wall + wake <= 0.0 {
        return water;
    }
    normal /= max(0.45, length(normal));
    let inward = 0.70710678 * vec2<f32>(normal.y - normal.x, normal.y + normal.x);
    let incidence = clamp(dot(inward, dir), -1.0, 1.0);
    let strike = moving * max(0.0, incidence);
    let slip = moving * (1.0 - abs(incidence));
    let dist = clamp(wall + 0.12 * wave, 0.0, 1.0);
    let crest = 1.0 - sstep(0.0, 0.34, abs(dist - 0.46));
    let jet = sstep(0.0, 0.16, wall) * (1.0 - sstep(0.65, 1.05, dist));
    var c = water;
    if wall > 0.0 {
        let reach = normal * vec2<f32>(14.0, 9.0) * scale * (1.0 + 0.18 * wave);
        let bank_pos = clamp(xy + vec2<i32>(round(reach)), vec2<i32>(0), last);
        let bank = textureLoad(under_tex, bank_pos, 0).rgb;
        c = mix(c, bank * vec3<f32>(0.68, 0.80, 0.84), wall * (0.18 + 0.10 * rock));
        c *= 1.0 - wall * (0.13 + 0.16 * rock);
    }
    let swirl = max(wake, (0.25 + 0.75 * rock) * jet * slip);
    var threads = 0.0;
    if swirl > 0.0 && moving > 0.0 {
        let age = fract(t / 600.0);
        let k = i32(floor(t / 600.0));
        let a = 3.9 * (tile - f.v * (0.6 * age));
        let b = a + f.v * 2.34;
        threads = mix(river_streak(a, dir, wake, k),
                      river_streak(b, dir, wake, (k + 1) % 6000), age);
    }
    let rush = (0.16 + 0.68 * rock) * (0.20 + strike + 0.54 * slip);
    let bow = crest * jet * rush * clamp(0.80 + 0.5 * wave, 0.24, 1.3);
    let streak = moving * swirl * (0.06 + 0.88 * threads);
    let highlight = clamp(bow + streak, 0.0, 0.82);
    return mix(c, vec3<f32>(0.76, 0.94, 0.96), highlight * sstep(0.0, 0.55, depth));
}

// Projected ballistic sheet and receiving pool, matching cascade.cpp.
fn cascade_sample(marker: CascadeMarker, px: vec2<f32>) -> vec4<f32> {
    let lip = marker.path.xy;
    let pool_pos = marker.path.zw;
    let half_width = marker.shape.x;
    let fall = marker.shape.y;
    let seed = marker.shape.z;
    if (half_width <= 0.0 || fall <= 0.0 ||
        px.x < min(lip.x, pool_pos.x) - 2.2 * half_width ||
        px.x > max(lip.x, pool_pos.x) + 2.2 * half_width) {
        return vec4<f32>(0.0);
    }
    let dx = pool_pos.x - lip.x;
    let dy = pool_pos.y - lip.y - fall;
    let relative_y = px.y - lip.y;
    let disc = dy * dy + 4.0 * fall * relative_y;
    var sample_value = vec4<f32>(0.0);
    if (disc >= 0.0) {
        let root = sqrt(disc);
        let times = vec2<f32>(-dy + root, -dy - root) / (2.0 * fall);
        for (var i = 0u; i < 2u; i += 1u) {
            let time = times[i];
            if (time >= 0.0 && time <= 1.0) {
                let width = half_width * (1.0 - 0.20 * time + 0.32 * time * time * time);
                let cross = (px.x - (lip.x + dx * time)) / width;
                let coverage = (1.0 - smoothstep(0.65, 1.0, abs(cross))) *
                               smoothstep(0.0, 0.18, time) *
                               smoothstep(0.0, 0.14 * half_width, root);
                if (coverage > sample_value.w) {
                    sample_value = vec4<f32>(cross, time * time, seed, coverage);
                }
            }
        }
    }
    let pool = (px.y - pool_pos.y) / max(half_width * 0.65, 1.0);
    if (pool >= 0.0 && pool <= 1.0) {
        let width = half_width * (1.12 + 0.65 * pool);
        let drift = clamp(dx, -half_width, half_width) * (0.35 * pool);
        let cross = (px.x - pool_pos.x - drift) / width;
        let coverage = (1.0 - smoothstep(0.65, 1.0, abs(cross))) *
                       (1.0 - smoothstep(0.0, 1.0, pool));
        if (coverage > sample_value.w) {
            sample_value = vec4<f32>(cross, 1.0 + 0.35 * pool, seed, coverage);
        }
    }
    return sample_value;
}

fn cascade_shade(sample_value: vec4<f32>, t_ms: f32, detail: f32) -> vec3<f32> {
    if (sample_value.w <= 0.0) {
        return vec3<f32>(0.0);
    }
    let tau = 6.28318530718;
    let t = (t_ms - 48000.0 * floor(t_ms / 48000.0)) / 48000.0;
    let p = sample_value.y;
    let age = sqrt(min(p, 1.0));
    let cross = sample_value.x;
    let seed = sample_value.z;
    let ribbon = sin(tau * (2.3 * cross + 0.23 * age + seed));
    let parcels = sin(tau * (3.1 * age - 96.0 * t + 0.42 * ribbon + seed));
    let pool = max(0.0, p - 1.0) / 0.35;
    let sheet = 1.0 - smoothstep(0.0, 0.46, pool);
    let impact = smoothstep(0.78, 1.0, p) * (1.0 - smoothstep(0.0, 1.0, pool));
    let radius = sqrt(cross * cross + 2.0 * pool * pool);
    let ripples = sin(tau * (2.0 * radius - 64.0 * t + seed));
    let fine = clamp(detail, 0.0, 1.0);
    let beads = fine * smoothstep(0.67, 0.94, p) * sheet *
                smoothstep(0.70, 1.0, ribbon * parcels);
    let light = sheet * (0.15 + fine * (0.085 * ribbon + 0.058 * parcels)) +
                0.22 * beads + impact * (0.12 + 0.084 * ripples);
    return sample_value.w * vec3<f32>(light, 0.0, 0.15 * sheet + 0.23 * impact);
}

// sea::river_current_light. Each patch of travelling crests is a directional
// difference on the water plane. Rotate the noise grid away from the tile axes.
// Only the short displacement and the probe turn with the local velocity.
fn river_crest(p: vec2<f32>, probe: vec2<f32>, seed: i32) -> f32 {
    let a = p + probe;
    let b = p - probe;
    return g_noise3_at(a.x, a.y, seed) - g_noise3_at(b.x, b.y, seed);
}

fn river_current_light(x: vec2<f32>, f: FlowSample, t: f32, detail: f32) -> f32 {
    let speed = length(f.v);
    if speed <= 0.0 {
        return 0.0;
    }
    let rot = mat2x2<f32>(vec2<f32>(0.8, 0.6), vec2<f32>(-0.6, 0.8));
    let scale = 2.7 + 1.15 * detail;
    let p = (rot * x) * scale;
    let v = rot * f.v;
    let probe = v * (0.28 / speed);
    // Two snapshots straddling this instant. Neither traces farther than
    // 0.9 s, even at a bend. Reseed at zero weight, including on the hour.
    let k = i32(floor(t / 900.0));
    let w = (t - f32(k) * 900.0) / 900.0;
    let travel = v * (0.9 * scale);
    let a = river_crest(p - travel * w, probe, k);
    let b = river_crest(p + travel * (1.0 - w), probe, (k + 1) % 4000);
    let slope = mix(a, b, w) / sqrt(w * w + (1.0 - w) * (1.0 - w));
    let gain = sstep(0.0, 0.16, speed) * (1.0 - 0.60 * sstep(1.0, 4.0, f.shear));
    return gain * clamp(slope * (0.31 + 0.30 * max(slope, 0.0)), -0.15, 0.24);
}

// Overlap short wave trains anchored on the water plane. Rotate only the
// displacement from each anchor into the current's frame. Rotating the
// absolute coordinates would make a small direction change at a bend jump
// through dozens of wavelengths. The long streaks and finer cross ripples
// travel together but have different directions and phases.
fn river_wave_trains(p: vec2<f32>, dir: vec2<f32>, seed: i32, detail: f32) -> vec2<f32> {
    let ij = vec2<i32>(floor(p));
    let u = fract(p);
    let w = u * u * (3.0 - 2.0 * u);
    let side = vec2<f32>(-dir.y, dir.x);
    var slope = vec2<f32>(0.0);
    var energy = 0.0;
    for (var y = 0; y <= 1; y++) {
        for (var x = 0; x <= 1; x++) {
            let q = u - vec2<f32>(f32(x), f32(y));
            let r = hash3(ij.x + x, ij.y + y, seed);
            let jitter = fract(r * 37.7);
            let a = dot(q, dir);
            let b = dot(q, side) + (r - 0.5) * 0.39 * a;
            let bend = 0.15 * sin(6.2831853 * (a + jitter));
            let streak = 6.2831853 * ((1.14 + 1.53 * jitter) * b + bend + r);
            let ripple = 6.2831853 * ((1.64 + 1.7 * detail * r) * a + (jitter - 0.5) * b + jitter)
                       + 0.76 * sin(streak);
            let capillary = cos(1.81 * ripple - 0.72 * streak) * detail;
            let weight = select(1.0 - w.x, w.x, x == 1) * select(1.0 - w.y, w.y, y == 1);
            let strength = 0.58 + 0.66 * fract(r * 119.9);
            slope += weight * strength * vec2<f32>(0.092 * cos(ripple) + 0.033 * capillary,
                                                    0.110 * cos(streak) - 0.018 * capillary);
            energy += weight * weight;
        }
    }
    return slope * inverseSqrt(energy);
}

fn river_surface_tilt(tile: vec2<f32>, f: FlowSample, t: f32, detail: f32) -> vec2<f32> {
    let speed = length(f.v);
    let dir = f.v / max(0.035, speed);
    // Transport the two bracketing wave fields at the same local velocity.
    let k = i32(floor(t / 1200.0));
    let phase = (t - f32(k) * 1200.0) / 1200.0;
    let travel = f.v * 1.2;
    let scale = 1.38 + 0.82 * detail;
    let a = river_wave_trains((tile - travel * phase) * scale, dir, k, detail);
    let b = river_wave_trains((tile + travel * (1.0 - phase)) * scale, dir, (k + 1) % 3000, detail);
    let w = phase * phase * (3.0 - 2.0 * phase);
    let amp = sstep(0.01, 0.18, speed) * (1.0 - 0.52 * sstep(0.65, 3.0, f.shear));
    let n = mix(a, b, w) * (amp * inverseSqrt(w * w + (1.0 - w) * (1.0 - w)));
    return n.x * dir + n.y * vec2<f32>(-dir.y, dir.x);
}

// iso::river_flow_shade: (light, 0, tint) of an enhanced river pixel by
// flow-map advection of the ripple layers along the baked velocity, on the
// river's own water plane (E19). `px` is the scene pixel.
fn river_flow_shade(px: vec2<f32>, f: FlowSample, depth: f32, slope: f32, t: f32, detail: f32) -> vec3<f32> {
    let pyw = px.y + frame.river_lambda * f.level;
    let x = tile_pos(vec2<f32>(px.x, pyw));
    let u = f.v;
    // Light direction: the -x tile axis (as fluid_shade).
    let probe = 0.15;
    let x2 = vec2<f32>(x.x - probe, x.y);
    let psi = flow_psi(x);
    let rapids = sstep(5.0, 14.0, slope);
    var light = 0.0;
    let n = min(river.count, MAX_RIVER_LAYERS);
    for (var l = 0u; l < n; l++) {
        let layer = river.layers[l];
        if river.quality != 2u && layer.fades != 0.0 {
            continue;
        }
        let shear_fade = 1.0 - sstep(river.shear_from, river.shear_to, layer.period_ms * 0.001 * f.shear);
        var amp = layer.amp * shear_fade;
        if layer.fades != 0.0 {
            amp = amp * (detail * (1.0 + f.turb));
        }
        if amp == 0.0 || (layer.rapids != 0.0 && rapids <= 0.0) {
            continue;
        }
        let na = flow_layer_field(x, u, t, layer, psi);
        if layer.rapids != 0.0 {
            light += rapids * (river.rapids_base + amp * na);
        } else if river.quality == 0u {
            light += amp * river.low_tap_gain * layer.scale * na;
        } else {
            light += amp * (na - flow_layer_field(x2, u, t, layer, psi)) / probe;
        }
    }
    var tint = 0.15 * sstep(4.0, 0.0, depth);
    if f.turb + f.wake > 0.0 {
        let normal = river_current_detail(x, f, t, river.quality == 2u && detail > 0.45);
        let speed = length(u);
        let facing = (normal.x * u.x - normal.y * u.y) / max(speed, 0.035);
        let crest = max(0.0, facing);
        light += facing * 0.60 + crest * crest * 3.8;
        tint += (0.020 * f.turb + 0.028 * f.wake) / (1.0 + 0.33 * max(depth, 0.0));
    }
    return vec3<f32>(light, 0.0, tint);
}

// iso::surf_time / surf_bend / surf_phase / wave_height / runup_height / swash
// iso::kRiverSeaDist: shore distance (tiles) of the sea look blended into
// rivers at the coast (calm water, no surf).
const RIVER_SEA_DIST: f32 = 3.0;
const WAVE_HEIGHT: f32 = 6.0;
const BREAKER_INDEX: f32 = 0.78;
const RUNUP_GAIN: f32 = 1.6;
const RUNUP_MAX_TILES: f32 = 2.0;
fn surf_time(w: vec2<f32>, t: f32) -> f32 {
    let c = t / PERIOD_MS;
    return c + 0.6 * noise3(w.x * 0.08 + 2.3, w.y * 0.08, c * 0.3);
}
fn surf_bend(w: vec2<f32>, t: f32) -> f32 {
    return 1.4 * noise3(w.x * 0.12, w.y * 0.12, t * 0.00003)
        + 0.5 * noise3(w.x * 0.35 + 5.0, w.y * 0.35, t * 0.00005);
}
fn surf_phase(dist: f32, w: vec2<f32>, t: f32) -> f32 {
    return dist / SURF_WAVELENGTH + surf_time(w, t) + 0.35 * surf_bend(w, t);
}
fn wave_height(k: f32, w: vec2<f32>) -> f32 {
    let group_env = noise3(w.x * 0.05 + k * 0.19, w.y * 0.05, 7.1);
    let each = noise3(w.x * 0.3, w.y * 0.3, k * 1.37 + 0.5);
    return (0.3 + 0.7 * sstep(0.2, 0.8, group_env)) * (0.45 + 0.55 * each);
}
fn runup_height(a: f32, slope: f32) -> f32 {
    let h = a * WAVE_HEIGHT;
    let tan_b = max(slope * 0.04, 0.004);
    let xi = min(tan_b / sqrt(h * 0.04 / SURF_WAVELENGTH), 2.0);
    return min(RUNUP_GAIN * xi * h, RUNUP_MAX_TILES * max(slope, 0.2));
}
// (run-up, time since impact, wave height)
fn swash(dist: f32, slope: f32, w: vec2<f32>, t: f32) -> vec3<f32> {
    let p = surf_phase(dist, w, t) - 0.9;
    let k = floor(p);
    let since = p - k;
    let a = wave_height(k, w);
    let up = 0.08 + 0.1 * a;
    var shape = 0.0;
    if since < up {
        shape = sstep(0.0, up, since);
    } else {
        shape = pow(1.0 - min((since - up) / (0.85 - up), 1.0), 1.6);
    }
    return vec3<f32>(runup_height(a, slope) * shape, since, a);
}
fn slope_of(flags: u32) -> f32 {
    return f32(flags >> 2u) * 0.5;
}

// ---- Wave simulation sampling (gpu_fluid.rs, fluid.wgsl) ----

fn fluid_load(c: vec2<i32>) -> vec4<f32> {
    let n = frame.fluid_size;
    return textureLoad(fluid_tex, vec2<i32>(wrap(c.x, n), wrap(c.y, n)), 0);
}

// Whether tile position w lies inside the simulated window (with a margin
// for the 2 x 2 sample).
fn fluid_inside(w: vec2<f32>) -> bool {
    if frame.fluid_on == 0u {
        return false;
    }
    let c = vec2<i32>(floor(w * frame.fluid_cpt - 0.5)) - frame.fluid_origin;
    return c.x >= 1 && c.y >= 1 && c.x < frame.fluid_size - 2 && c.y < frame.fluid_size - 2;
}

// Smooth [0..1] blend weight inside the fluid window: 1.0 in the core, smoothly
// fading to 0.0 across the outer 12% border band so max-zoom-out never shows a
// hard rectangular seam between fluid water and procedural wave water.
fn fluid_weight(w: vec2<f32>) -> f32 {
    if frame.fluid_on == 0u {
        return 0.0;
    }
    let p = w * frame.fluid_cpt - 0.5 - vec2<f32>(frame.fluid_origin);
    let max_c = f32(frame.fluid_size - 2);
    if p.x < 1.0 || p.y < 1.0 || p.x >= max_c || p.y >= max_c {
        return 0.0;
    }
    let edge = min(min(p.x - 1.0, max_c - p.x), min(p.y - 1.0, max_c - p.y));
    let band = max(4.0, f32(frame.fluid_size) * 0.12);
    return sstep(0.0, band, edge);
}

struct FluidSample {
    // surface elevation over the wet cells, its gradient per tile, foam
    s: vec4<f32>,
    // bilinear weight of the wet cells (0 = all dry)
    wet: f32,
    // Transport on the two staggered faces, in tiles per second.
    velocity: vec2<f32>,
}

fn fluid_wet(c: vec2<i32>, eta: f32) -> f32 {
    let n = frame.fluid_size;
    let h = textureLoad(fluid_depth, vec2<i32>(wrap(c.x, n), wrap(c.y, n)), 0).r;
    return select(0.0, 1.0, eta + h > 0.02);
}

// The simulated surface at tile position w: elevation interpolated from
// the wet cells only (dry cells hold their bed), so the waterline follows
// the precise pixel terrain plus the simulated water level.
fn fluid_sample(w: vec2<f32>) -> FluidSample {
    let c = w * frame.fluid_cpt - 0.5;
    let c0 = vec2<i32>(floor(c));
    let f = c - floor(c);
    let a = fluid_load(c0);
    let b = fluid_load(c0 + vec2<i32>(1, 0));
    let d = fluid_load(c0 + vec2<i32>(0, 1));
    let e = fluid_load(c0 + vec2<i32>(1, 1));
    let wa = (1.0 - f.x) * (1.0 - f.y) * fluid_wet(c0, a.x);
    let wb = f.x * (1.0 - f.y) * fluid_wet(c0 + vec2<i32>(1, 0), b.x);
    let wd = (1.0 - f.x) * f.y * fluid_wet(c0 + vec2<i32>(0, 1), d.x);
    let we = f.x * f.y * fluid_wet(c0 + vec2<i32>(1, 1), e.x);
    let sw = wa + wb + wd + we;
    let eta = (wa * a.x + wb * b.x + wd * d.x + we * e.x) / max(sw, 1e-6);
    let foam = mix(mix(a.w, b.w, f.x), mix(d.w, e.w, f.x), f.y);
    // Gradient over wet neighbours (dry ones take the wet mean).
    let ea = select(eta, a.x, wa > 0.0);
    let eb = select(eta, b.x, wb > 0.0);
    let ed = select(eta, d.x, wd > 0.0);
    let ee = select(eta, e.x, we > 0.0);
    let gx = mix(eb - ea, ee - ed, f.y) * frame.fluid_cpt;
    let gy = mix(ed - ea, ee - eb, f.x) * frame.fluid_cpt;
    let velocity = (wa * a.yz + wb * b.yz + wd * d.yz + we * e.yz) / max(sw, 1e-6);
    return FluidSample(vec4<f32>(eta, gx, gy, foam), sw, velocity);
}

// Shading (light, foam, tint) from the simulated surface (OPEN1503 Enhanced Water):
// crisp directional swell relief, sparkling capillary sun glints, rich turquoise coastal
// shallows, and finely aerated breaking surf + swash lace (zero deep-ocean blotches).
fn fluid_shade(fl: vec4<f32>, depth: f32, run: f32, w: vec2<f32>, t: f32, detail: f32) -> vec3<f32> {
    let s1 = noise3(w.x * 0.24 + t * 0.00011, w.y * 0.24 - t * 0.00004, t * 0.00006);
    let s2 = noise3(w.x * 0.62 - t * 0.00019, w.y * 0.62 + t * 0.00013, t * 0.00011);
    let cap1 = noise3(w.x * 2.4 + t * 0.00048, w.y * 2.4 - t * 0.00031, t * 0.00028) - 0.5;
    let cap2 = noise3(w.x * 5.2 - t * 0.00066, w.y * 5.2 + t * 0.00044, t * 0.00045) - 0.5;
    let cap3 = noise3(w.x * 9.5 + t * 0.00095, w.y * 9.5 + t * 0.00052, t * 0.00072) - 0.5;
    // Gentle layered ocean swell shading + crisp directional wave-slope relief.
    // Smoothly attenuate grid-sampled fluid slope at far zoom (detail -> 0) to prevent diagonal
    // moiré banding and match analytic wave_shade seamlessly during zoom/rotation fluid swaps.
    var light = SWELL * (0.60 * s1 + 0.40 * s2 - 0.5) * (2.0 - detail);
    let k = mix(0.085, 0.21, sstep(14.0, 2.5, depth)) * (0.12 + 0.88 * detail);
    light += k * clamp(fl.y * 0.55 - fl.z * 0.18, -0.85, 0.85);
    // Fine sparkling capillary wave glints (attenuated swell normal prevents broad ocean blobs)
    let nx = -(fl.y * (0.055 * (0.20 + 0.80 * detail)) +
               (cap1 * 0.34 + cap2 * 0.28 + cap3 * 0.18) * (0.40 + 0.60 * detail));
    let ny = -(fl.z * (0.055 * (0.20 + 0.80 * detail)) +
               (cap2 * 0.30 - cap1 * 0.22 + cap3 * 0.16) * (0.40 + 0.60 * detail));
    let nrm = normalize(vec3<f32>(nx, ny, 1.0));
    let half_vec = normalize(vec3<f32>(0.34, -0.22, 0.91));
    let ndh = max(dot(nrm, half_vec), 0.0);
    let sparkle = pow(ndh, 128.0) * (0.04 + 0.32 * detail);
    let sheen = pow(ndh, 24.0) * (0.01 + 0.025 * detail);
    // Aerated coastal breaker foam & swash lace (strictly driven by fluid breaker foam fl.w + shore runup)
    let fine = 0.55 * noise3(w.x * 3.4, w.y * 3.4, t * 0.0025)
        + 0.45 * noise3(w.x * 8.2 + 3.3, w.y * 8.2, t * 0.0042);
    let mottle = 0.52 + detail * (fine - 0.52);
    let froth = sstep(0.24, 0.72, mottle);
    var foam = clamp(fl.w * 0.78, 0.0, 0.94) * (0.22 + 0.78 * froth);
    let wet = depth + run;
    let edge = sstep(0.95, 0.0, wet) * sstep(-0.22, 0.12, wet) * sstep(0.03, 0.55, fl.w + 0.20);
    foam = max(foam, edge * (0.42 + 0.52 * froth));
    // Attenuate specular where opaque coastal foam sits
    light += (sparkle + sheen) * (1.0 - clamp(foam * 0.90, 0.0, 1.0));
    // Luminous turquoise shallows hugging beaches + subtle deep-water contrast
    let shallow_tint = mix(SHALLOW_TINT, SHALLOW_TINT * 1.32, detail) * sstep(TINT_DEPTH * 1.15, 0.0, depth);
    return vec3<f32>(light, clamp(foam, 0.0, 1.0), clamp(shallow_tint, 0.0, 0.56));
}

// iso::shade_apply (exact CPU parity for analytic wave_shade and rivers)
fn shade_apply(c: vec3<f32>, s: vec3<f32>) -> vec3<f32> {
    let base = mix(c, SHALLOW_COLOUR, s.z);
    let lit = clamp(base * (1.0 + s.x), vec3<f32>(0.0), vec3<f32>(1.0));
    let white = vec3<f32>(240.0, 246.0, 250.0) / 255.0;
    return clamp(lit + (white - lit) * s.y, vec3<f32>(0.0), vec3<f32>(1.0));
}

// OPEN1503 Enhanced Water (GPU fluid simulation): serene sunlit highlights + crisp coastal foam
fn shade_apply_fluid(c: vec3<f32>, s: vec3<f32>) -> vec3<f32> {
    let base = mix(c, SHALLOW_COLOUR, s.z);
    let sun_tint = vec3<f32>(1.04, 1.02, 0.96);
    let lit = base * (1.0 + clamp(s.x, -0.22, 0.22)) + max(s.x - 0.16, 0.0) * sun_tint * 0.42;
    let white = vec3<f32>(242.0, 249.0, 255.0) / 255.0;
    return clamp(lit + (white - lit) * s.y, vec3<f32>(0.0), vec3<f32>(1.0));
}

// Euclidean remainder (m > 0) with non-negative operands only (see wrapi in
// fluid.wgsl: GLSL leaves % with negative operands undefined).
fn wrap(a: i32, m: i32) -> i32 {
    if a >= 0 {
        return a % m;
    }
    return m - 1 - (-(a + 1)) % m;
}

fn pattern_px(p: vec2<i32>) -> vec2<i32> {
    return vec2<i32>(wrap(p.x, frame.pattern_size.x), wrap(p.y, frame.pattern_size.y));
}

fn premul(c: vec4<f32>) -> vec4<f32> {
    return vec4<f32>(c.rgb * c.a, c.a);
}

fn smoothed_sprite(p: vec2<i32>, layer: u32) -> vec4<f32> {
    return (premul(textureLoad(sea_sprite, pattern_px(p), layer, 0))
        + premul(textureLoad(sea_sprite, pattern_px(p + vec2<i32>(1, 0)), layer, 0))
        + premul(textureLoad(sea_sprite, pattern_px(p + vec2<i32>(0, 1)), layer, 0))
        + premul(textureLoad(sea_sprite, pattern_px(p + vec2<i32>(1, 1)), layer, 0))) / 4.0;
}

fn smoothed_filled(p: vec2<i32>, layer: u32) -> vec4<f32> {
    return (premul(textureLoad(sea_filled, pattern_px(p), layer, 0))
        + premul(textureLoad(sea_filled, pattern_px(p + vec2<i32>(1, 0)), layer, 0))
        + premul(textureLoad(sea_filled, pattern_px(p + vec2<i32>(0, 1)), layer, 0))
        + premul(textureLoad(sea_filled, pattern_px(p + vec2<i32>(1, 1)), layer, 0))) / 4.0;
}

fn unpremultiply(p: vec4<f32>) -> vec4<f32> {
    if p.a <= 0.0 {
        return vec4<f32>(0.0);
    }
    return vec4<f32>(p.rgb / p.a, p.a);
}

// Bit 31 of sea_smooth_layer: the original water is smoothed too (GpuLimits::smooth_original_sea).
const SEA_SMOOTH_ORIGINAL: u32 = 0x80000000u;
// Bit 30: the arrays hold the smoothed steps alone, from layer 0 on (GpuLimits::release_sea).
const SEA_SMOOTHED_ONLY: u32 = 0x40000000u;

// The original water's sea sprite at a scene pixel: as it is, or smoothed and blended.
fn original_sprite(px: vec2<i32>) -> vec4<f32> {
    let pi = pattern_px(px);
    if (frame.sea_smooth_layer & SEA_SMOOTH_ORIGINAL) == 0u {
        return textureLoad(sea_sprite, pi, frame.steps.x, 0);
    }
    let n = frame.sea_smooth_layer & ~(SEA_SMOOTH_ORIGINAL | SEA_SMOOTHED_ONLY);
    if n != 0u || (frame.sea_smooth_layer & SEA_SMOOTHED_ONLY) != 0u {
        return unpremultiply(mix(textureLoad(sea_sprite, pi, frame.steps.x + n, 0),
                                 textureLoad(sea_sprite, pi, frame.steps.y + n, 0), frame.frac));
    }
    return unpremultiply(mix(smoothed_sprite(px, frame.steps.x),
                             smoothed_sprite(px, frame.steps.y), frame.frac));
}

// The sea over the pass-1 result: sea::shade_sea. After a wave window switch the sea is
// shaded twice for GpuLimits::wave_fade_ms, with the analytic waves and with the simulated
// ones, and the two colours are mixed by the weight of the simulation: the waves never
// pop in (OQ-076).
@fragment
fn sea_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    if frame.fluid_on == 0u || frame.fluid_fade >= 1.0 {
        return sea_shade(pos, true);
    }
    let analytic = sea_shade(pos, false);
    if frame.fluid_fade <= 0.0 {
        return analytic;
    }
    return mix(analytic, sea_shade(pos, true), frame.fluid_fade);
}

// Velocity and height perturbations around a resolved obstacle/rapid.
// A dry neighbour contributes zero and the absorbing edge fades to the baked field.
fn river_motion(p: vec2<f32>) -> vec3<f32> {
    if river_dynamic.size.x == 0u {
        return vec3<f32>(0.0);
    }
    let grid = (p - river_dynamic.origin) * river_dynamic.inv_cell - 0.5;
    let base = vec2<i32>(floor(grid));
    if any(base < vec2<i32>(0)) || any(base + 1 >= vec2<i32>(river_dynamic.size)) {
        return vec3<f32>(0.0);
    }
    let ij = u32(base.y) * river_dynamic.size.x + u32(base.x);
    let s = river_dynamic.size.x;
    let a = river_dynamic.cells[ij];
    let b = river_dynamic.cells[ij + 1u];
    let c = river_dynamic.cells[ij + s];
    let d = river_dynamic.cells[ij + s + 1u];
    let f = fract(grid);
    return mix(mix(a.xyz * a.w, b.xyz * b.w, f.x), mix(c.xyz * c.w, d.xyz * d.w, f.x), f.y);
}

// Project the whole measured lip. Remove the slope of the cross-section
// before solving for flight time, then stretch fine ribbons with gravity.
// The wet field clips both banks and the opaque object pass covers the sheet.
fn coastal_fall(c: vec3<f32>, pixel: vec2<f32>, run: f32, t: f32) -> vec3<f32> {
    var best = vec4<f32>(0.0);
    for (var i = 0u; i < river.counts.z; i++) {
        let m = river.cascades[i];
        let lip = m.path.xy;
        let path = m.path.zw - lip;
        let slope = m.shape.w;
        let x = pixel.x - lip.x;
        if abs(x) > 1.4 * m.shape.x + abs(path.x) {
            continue;
        }
        let fall = m.shape.y;
        let dy = path.y - fall - slope * path.x;
        let y = pixel.y - lip.y - slope * x;
        // A fall facing away from the viewer hides its own lower face.
        // Only the rolling crest remains visible at this projection.
        let front = dy >= 0.0;
        let h = max(0.82 * fall, fall + dy);
        var f = select(-y / h, y / h, front);
        if !front && f > -0.5 && f < 1.8 {
            let curl = noise3(10.0 * x / frame.tile_w, f - t * 1.7, 24.0 * m.shape.z);
            f += 0.42 * (curl - 0.5);
        }
        if f < -0.22 || f > 1.44 {
            continue;
        }
        let disc = max(0.0, dy * dy + 4.0 * fall * y);
        let age = select(f, (sqrt(disc) - dy) / (2.0 * fall), front);
        let across = (x - path.x * clamp(age, 0.0, 1.0)) / m.shape.x;
        // The channel opens over a shallow shelf on the seaward side of
        // the crest. Spread over it up to the visible bank, clipped by depth.
        let spread = 1.0 + 0.28 * sstep(-0.15, 0.90, f);
        let edge = (1.0 - sstep(0.96, 1.12, abs(across) / spread)) * sstep(-0.16, 0.08, f) *
                   (1.0 - sstep(0.94, 1.32, f)) * select(0.62, 1.0, front);
        if edge > best.w {
            best = vec4<f32>(across * m.shape.x / frame.tile_w, age, m.shape.z, edge);
        }
    }
    if best.w == 0.0 {
        return c;
    }
    let flight = best.y + 0.035 * clamp(run, -2.0, 2.0) * max(0.0, best.y);
    let seed = 43.0 * best.z;
    let ripple = noise3(best.x * 11.0, 2.8 * flight - 2.8 * t, seed + t * 0.62);
    let cross = best.x + 0.042 * (ripple - 0.5);
    let stream = noise3(36.0 * cross, 4.4 * flight - 5.3 * t, seed);
    let spray = noise3(64.0 * cross, 12.0 * flight - 14.9 * t, seed + t * 1.5);
    let impact = sstep(0.70, 0.98, flight + 0.20 * (ripple - 0.5));
    let bubbles = sstep(0.26, 0.72, 0.48 * stream + 0.37 * spray + 0.15 * ripple);
    let base = mix(c, vec3<f32>(0.10, 0.37, 0.44), 0.52) * (0.72 + 0.52 * ripple);
    let white = clamp(0.06 + 0.16 * flight + 0.32 * impact + (0.46 + 0.35 * impact) * bubbles,
                      0.0, 0.96);
    return mix(c, mix(base, vec3<f32>(0.93, 0.98, 1.0), white), best.w);
}

// Travel time along a widening surface jet. Velocity decays with distance,
// while the coastal velocity bends the two shear layers independently.
// Returns concentration, light, wet film and entrained air.
fn plume_sample(p: vec2<f32>, v: vec2<f32>, surface: vec4<f32>, t: f32) -> vec4<f32> {
    var film = 0.0;
    var dye = 0.0;
    var gleam = 0.0;
    var air = 0.0;
    for (var i = 0u; i < river.counts.y; i++) {
        let o = river.plumes[i];
        let r = p - o.path.xy;
        let dir = o.path.zw;
        let width = clamp(o.shape.x, 0.6, 4.0);
        let reach = clamp(2.2 + 6.2 * sqrt(o.shape.y) + width + 1.6 * o.shape.w, 2.0, 12.0);
        let along = dot(r, dir);
        if along < -0.75 || along > reach {
            continue;
        }
        let side = vec2<f32>(-dir.y, dir.x);
        let d = max(along, 0.0);
        let radius = width * 0.58 + d * 0.32;
        // The coastal grid sees the original terrain. The finer river bed
        // crosses that surface at an outlet. Keep a shallow moving film over
        // this part of the shelf even in the trough of an incoming wave.
        let core = (1.0 - sstep(0.52, 1.0, abs(dot(r, side)) / radius)) *
                   (1.0 - sstep(0.45, 1.0, d / reach)) * sstep(-0.75, -0.05, along);
        film = max(film, core * sstep(0.0, 0.04, o.shape.y));
        // A trough can move the tracer but cannot move the bed. The wet film
        // above is evaluated before rejecting a laterally deflected streak.
        let rel = dot(r, side) - clamp(dot(v, side), -0.85, 0.85) * min(0.12 + 0.25 * d, 0.9);
        if abs(rel) > 1.25 * radius {
            continue;
        }
        let speed = clamp(o.shape.z, 0.28, 2.5);
        let current = clamp(dot(v, dir), -speed, speed);
        let incoming = sstep(0.0, 0.75 * speed, -current);
        let age = t * 0.001;
        let seed = dot(o.path.xy, vec2<f32>(0.31, 0.57));
        let travel = along * (1.0 + d * 0.085) - current * 0.36 - age * speed;
        let bend = noise3(rel * 1.8, travel * 1.2, seed + age * 0.52) - 0.5;
        let s = rel / radius + bend * (0.12 + min(0.38, 0.15 * d));
        let strength = sstep(0.0, 0.14, o.shape.y) * sstep(-0.70, 0.08, along);
        let core_end = reach * (1.0 - 0.40 * incoming);
        let density = strength * (1.0 - sstep(0.14, 1.0, d / core_end)) *
                      (1.0 - sstep(0.54, 1.13, abs(s))) * sqrt(0.58 * width / radius);
        if density <= 0.0 {
            continue;
        }
        let shear = sstep(0.25, 0.76, abs(s));
        let arc = travel + 0.38 * s * s + bend * 0.31;
        let eddy = noise3(arc * 4.2, s * width * 3.8 + bend * 1.5, seed + age * 0.85);
        let flecks = noise3(arc * 16.0, rel * 20.0 + eddy * 2.7, seed + age * 1.8);
        let crest = sstep(0.30, 0.84, 0.52 * eddy + 0.48 * flecks);
        let plunge = sstep(0.0, 0.36, o.shape.w) * (1.0 - sstep(0.18, 1.7, d));
        // A counter-current shortens the jet. Whitecaps collect at the
        // converging front, with a second, slower trail at either edge.
        let compression = incoming * (0.45 + 0.55 * sstep(-0.5, 0.8, surface.x));
        let trail = (1.0 - sstep(0.15, 0.95, d / core_end)) * sstep(0.0, 0.35, speed);
        let froth = crest * (0.10 + 0.34 * shear + 0.52 * plunge + 0.27 * trail +
                             0.63 * compression + 0.24 * surface.w);
        air = max(air, density * froth);
        dye = max(dye, density);
        gleam += density * (0.38 * (eddy - 0.5) + 0.21 * (flecks - 0.5) + 0.17 * bend);
    }
    return vec4<f32>(dye, clamp(gleam, -0.23, 0.23), film, min(0.92, air));
}

fn sea_shade(pos: vec4<f32>, allow_fluid: bool) -> vec4<f32> {
    let px = scene_px(pos);
    let under = textureLoad(under_tex, vec2<i32>(floor(pos.xy)), 0).rgb;
    var cover = 255u;
    var shore = 255u;
    var depth = 255u;
    var flags = 1u;
    if (chunk.flags & 4u) != 0u {
        let f = textureLoad(field_tex, chunk_local(px), 0);
        cover = f.r;
        shore = f.g;
        depth = f.b;
        flags = f.a;
    }
    if cover == 0u {
        return vec4<f32>(under, 1.0 - piece.transparent);
    }
    let enhanced = frame.enhanced != 0u;
    // Original: the original's waterline; enhanced: the smooth waterline
    // with a soft edge (sea::smooth_height).
    let sd = (f32(depth) - DEPTH_BIAS) / DEPTH_SCALE;
    var alpha = 1.0;
    let pw = vec2<f32>(f32(px.x), f32(px.y) + frame.raise);
    let wpos = tile_pos(pw);
    // Extend tiled ocean seamlessly past [0, world_size) so far zoom / corner pans never reveal
    // solid black void triangles (range_veil_fs still clips range/territory veils at world_size).
    let is_river = (flags & 2u) != 0u;
    let overlap = is_river && shore < 254u && frame.river_flow != 0.0;
    let fw = select(0.0, fluid_weight(wpos), allow_fluid && enhanced && (!is_river || overlap));
    let use_fluid = fw > 0.0;
    var fl = vec4<f32>(0.0);
    var plume = vec4<f32>(0.0);
    var run = 0.0;
    if use_fluid {
        // Water where the simulated surface lies above the pixel's terrain
        // (wetting and drying in fluid.wgsl): the run-up is simulated.
        let fs = fluid_sample(wpos);
        fl = fs.s;
        run = fl.x;
        var fl_alpha = sstep(-0.5 * SHORE_EDGE, SHORE_EDGE, sd + run) * sstep(0.0, 0.2, fs.wet);
        if river.counts.y > 0u && sd > 0.0 {
            plume = plume_sample(wpos, fs.velocity, fl, frame.river_time_ms);
            fl_alpha = max(fl_alpha, plume.z * sstep(0.0, 0.45, sd));
        }
        if overlap {
            // The higher-resolution channel has its own bed below the lip.
            // A dry coarse sea cell cannot punch through this water column.
            fl_alpha = max(fl_alpha, sstep(-SHORE_EDGE, SHORE_EDGE, sd));
        }
        if fw < 1.0 {
            var w_run = 0.0;
            if sd < SWASH_DEPTH {
                w_run = swash(f32(shore) / SHORE_SCALE, slope_of(flags), wpos, frame.time_ms).x;
            }
            let w_alpha = sstep(-SHORE_EDGE, SHORE_EDGE, sd + w_run);
            alpha = mix(w_alpha, fl_alpha, fw);
        } else {
            alpha = fl_alpha;
        }
    } else if enhanced {
        if sd < SWASH_DEPTH && (flags & 2u) == 0u {
            run = swash(f32(shore) / SHORE_SCALE, slope_of(flags), wpos, frame.time_ms).x;
        }
        alpha = sstep(-SHORE_EDGE, SHORE_EDGE, sd + run);
    } else if (flags & 1u) == 0u {
        alpha = 0.0;
    }
    if alpha <= 0.0 {
        return vec4<f32>(under, 1.0 - piece.transparent);
    }
    let pi = vec2<i32>(wrap(px.x, frame.pattern_size.x), wrap(px.y, frame.pattern_size.y));
    var sprite = textureLoad(sea_sprite, pi, frame.steps.x, 0);
    var filled = textureLoad(sea_filled, pi, frame.steps.x, 0);
    if enhanced || (frame.sea_smooth_layer & SEA_SMOOTH_ORIGINAL) != 0u {
        // sea::SeaPattern::smoothed: 2 x 2 premultiplied average (removes the
        // checkerboard), blended into the next step. Made at upload when the arrays
        // have room (sea_smooth_layer): one load per step instead of four.
        var s: vec4<f32>;
        var f: vec4<f32>;
        let n = frame.sea_smooth_layer & ~SEA_SMOOTH_ORIGINAL;
        if n != 0u {
            s = mix(textureLoad(sea_sprite, pi, frame.steps.x + n, 0),
                    textureLoad(sea_sprite, pi, frame.steps.y + n, 0), frame.frac);
            f = mix(textureLoad(sea_filled, pi, frame.steps.x + n, 0),
                    textureLoad(sea_filled, pi, frame.steps.y + n, 0), frame.frac);
        } else {
            s = mix(smoothed_sprite(px, frame.steps.x), smoothed_sprite(px, frame.steps.y), frame.frac);
            f = mix(smoothed_filled(px, frame.steps.x), smoothed_filled(px, frame.steps.y), frame.frac);
        }
        sprite = unpremultiply(s);
        filled = unpremultiply(f);
    }
    var c = under * (1.0 - sprite.a) + sprite.rgb * sprite.a;
    var open = f32(cover - 1u) / 254.0;
    if enhanced {
        // iso::deep_water
        open = max(open, sstep(DEEP_FROM, DEEP_TO, max(sd, 0.0)));
    }
    if open > 0.0 {
        c = mix(c, filled.rgb, open);
    }
    if enhanced {
        let p = vec2<f32>(f32(px.x), f32(px.y) + frame.raise);
        let w = tile_pos(p);
        let detail = sstep(24.0, 64.0, frame.tile_w);
        if (flags & 2u) != 0u {
            // Near the sea (shore = distance / kRiverBlend · 254) the river
            // takes on the sea's look (Scene::blend_rivers_into_sea).
            // The flow shading where the chunk's lattice has a flow
            // (sea::river_pixel_shade), else the legacy shimmer.
            var rs = vec3<f32>(0.0);
            var flowing = false;
            if frame.river_flow != 0.0 && (chunk.flags & 32u) != 0u && piece.kind == 0u {
                var fs = flow_at(px - chunk.origin);
                if fs.valid >= river.min_valid {
                    let tile = tile_pos(vec2<f32>(f32(px.x), f32(px.y) + frame.river_lambda * fs.level));
                    // The analytic half of a window fade must stay independent
                    // of the state in the newly populated dynamics patch.
                    var motion = vec3<f32>(0.0);
                    if allow_fluid && frame.fluid_on != 0u {
                        motion = river_motion(tile);
                    }
                    fs.v += motion.xy;
                    fs.level += 25.0 * motion.z;
                    let rt = frame.river_time_ms;
                    rs = river_flow_shade(vec2<f32>(px), fs, sd, slope_of(flags), rt, detail);
                    rs.x += clamp(2.0 * motion.z + 0.22 * (motion.x - motion.y), -0.14, 0.14);
                    if river.quality != 0u && shore > 0u {
                        // Keep the original smoothed premultiplied water palette and bed
                        // transmission so river and ocean water share the same smooth texture
                        // without raw 50%-checkerboard stippling or mouth seams.
                        let live_gpu = allow_fluid && frame.fluid_on != 0u;
                        let first = frame.sea_smooth_layer;
                        var base = textureLoad(sea_sprite, pi, first, 0);
                        var deep = textureLoad(sea_filled, pi, first, 0);
                        if first == 0u {
                            base = smoothed_sprite(px, 0u);
                            deep = smoothed_filled(px, 0u);
                        }
                        let water = mix(base.rgb + under * (1.0 - base.a), deep.rgb, open);
                        let opacity = mix(base.a, deep.a, open);
                        let wet = sstep(0.0, 0.35, opacity);
                        let inland = min(f32(shore) / 254.0, 1.0);
                        if live_gpu {
                            let tilt = river_surface_tilt(tile, fs, rt, detail);
                            var bed = water;
                            if river.quality == 2u && open < 1.0 && sd > 0.0 {
                                // Bend the view through shallow water using the same facets
                                // that catch the sky. The under pass contains only the bed.
                                let delta = vec2<f32>(tilt.y - tilt.x, 0.5 * (tilt.x + tilt.y));
                                let offset = vec2<i32>(round(delta * min(frame.tile_w * 0.22, sd * 3.5)));
                                let xy = vec2<i32>(floor(pos.xy)) + offset;
                                let last = vec2<i32>(frame.view_size) - 1;
                                let bent = textureLoad(under_tex, clamp(xy, vec2<i32>(0), last), 0).rgb;
                                bed += (bent - under) * (0.24 * (1.0 - open) * wet);
                            }
                            let normal = normalize(vec3<f32>(-tilt, 1.0));
                            let view = vec3<f32>(0.612372, 0.612372, 0.5);
                            let grazing = 1.0 - clamp(dot(view, normal), 0.0, 1.0);
                            let fresnel = (0.02 + 0.98 * pow(grazing, 5.0)) * (0.55 + 0.45 * inland);
                            let facet = normal.xy - vec2<f32>(-0.18, 0.105);
                            let sun = exp2(-230.0 * dot(facet, facet));
                            let sky = vec3<f32>(0.64, 0.81, 0.88);
                            let lit = mix(bed * (1.0 + 1.18 * tilt.x), sky, fresnel)
                                    + vec3<f32>(0.17, 0.18, 0.16) * sun;
                            c = mix(c, mix(bed, lit, wet), inland);
                        } else {
                            let glow = river_current_light(tile, fs, rt, detail) * wet;
                            c = mix(c, water * (1.0 + glow), inland);
                        }
                    }
                    if allow_fluid && frame.fluid_on != 0u && river.quality == 2u &&
                       detail > 0.0 && fs.turb + fs.wake > 0.0 {
                        let n = river_current_detail(tile, fs, rt, detail > 0.45);
                        let dir = fs.v / max(0.035, length(fs.v));
                        let tilt = n.x * dir + n.y * vec2<f32>(-dir.y, dir.x);
                        let delta = vec2<f32>(tilt.y - tilt.x, 0.5 * (tilt.x + tilt.y));
                        let xy = vec2<i32>(floor(pos.xy));
                        let last = vec2<i32>(frame.view_size) - 1;
                        let offset = vec2<i32>(round(delta * (detail * min(30.0, sd * 7.0))));
                        let bent = textureLoad(under_tex, clamp(xy + offset, vec2<i32>(0), last), 0).rgb;
                        let rough = sstep(0.02, 0.70, fs.turb + fs.wake);
                        let transmission = (1.0 - open) * sstep(0.0, 1.2, sd) * rough;
                        c += (bent - under) * (0.21 * transmission);
                        // Only the submerged terrain/lower bank is in the under pass.
                        // Attenuate the bank reflection over deeper and calmer water.
                        let mirror = xy + vec2<i32>(offset.x, -i32(0.20 * frame.tile_h) + offset.y);
                        let bank = textureLoad(under_tex, clamp(mirror, vec2<i32>(0), last), 0).rgb;
                        let bank_weight = 1.0 - sstep(1.0, 4.0, sd);
                        c = mix(c, bank, 0.045 * transmission * bank_weight * detail);
                    }
                    if allow_fluid && frame.fluid_on != 0u && river.quality != 0u && sd > 0.0 {
                        let contact = river_contact_light(c, vec2<i32>(floor(pos.xy)), tile, fs, sd, rt);
                        c = mix(c, contact, sstep(0.0, 90.0, f32(shore)));
                    }
                    flowing = true;
                }
            }
            if !flowing {
                rs = river_shade(w, sd, slope_of(flags), frame.time_ms);
            }
            let kb = min(f32(shore) / 254.0, 1.0);
            var ss = rs;
            if kb < 1.0 {
                let rfw = select(0.0, fluid_weight(wpos), allow_fluid);
                var coast_fl = fl;
                if rfw > 0.0 && !use_fluid {
                    coast_fl = fluid_sample(wpos).s;
                }
                if rfw >= 1.0 {
                    ss = fluid_shade(coast_fl, sd, coast_fl.x, w, frame.time_ms, detail);
                } else if rfw > 0.0 {
                    let s_fl = fluid_shade(coast_fl, sd, coast_fl.x, w, frame.time_ms, detail);
                    let s_wv = wave_shade(RIVER_SEA_DIST, sd, 0.0, w, frame.time_ms, detail);
                    ss = mix(s_wv, s_fl, rfw);
                } else {
                    ss = wave_shade(RIVER_SEA_DIST, sd, 0.0, w, frame.time_ms, detail);
                }
            }
            var shade = mix(ss, rs, kb);
            if frame.river_flow != 0.0 && (chunk.flags & 32u) != 0u && piece.kind == 0u {
                var best = vec4<f32>(0.0);
                for (var j = river.counts.z; j < river.counts.x; j++) {
                    let sample_value = cascade_sample(river.cascades[j], vec2<f32>(px));
                    if sample_value.w > best.w {
                        best = sample_value;
                    }
                }
                var drop = cascade_shade(best, frame.river_time_ms, detail);
                if best.w > 0.0 && allow_fluid && frame.fluid_on != 0u &&
                   river.quality == 2u && detail > 0.0 {
                    // Track entrained air down the sheet in parcel time. The
                    // wave crest moves the impact upstream. Aeration disperses
                    // over the pool rather than forming an even blue stripe.
                    let t = frame.river_time_ms * 0.001;
                    let p = best.y + clamp(run * 0.018, -0.10, 0.10);
                    let age = sqrt(max(0.0, p));
                    let across = best.x + 0.05 * sin(13.0 * age - 8.0 * t + best.z);
                    let spray = noise3(across * 15.0 + best.z, 9.0 * age - 5.2 * t, 1.7 * t);
                    let beads = noise3(across * 30.0, 20.0 * age - 12.0 * t, best.z * 41.0);
                    let broken = smoothstep(0.28, 0.78, 0.55 * spray + 0.45 * beads);
                    let impact = smoothstep(0.68, 1.01, p) * (1.0 - smoothstep(1.02, 1.34, p));
                    let air = best.w * detail * (0.10 + 0.62 * impact) * broken;
                    drop.x *= 0.58 + 0.56 * spray;
                    drop.y += (1.0 - shade.y) * air;
                    drop.z *= 0.48;
                }
                shade += drop;
                shade.z = min(shade.z, 1.0);
            }
            let coast = select(0.0, (1.0 - kb) * fluid_weight(wpos), allow_fluid);
            c = mix(shade_apply(c, shade), shade_apply_fluid(c, shade), coast);
        } else if use_fluid {
            let c_fl = shade_apply_fluid(c, fluid_shade(fl, sd, run, w, frame.time_ms, detail));
            if fw < 1.0 {
                let c_wv = shade_apply(c, wave_shade(f32(shore) / SHORE_SCALE, sd, slope_of(flags), w, frame.time_ms, detail));
                c = mix(c_wv, c_fl, fw);
            } else {
                c = c_fl;
            }
        } else {
            c = shade_apply(c, wave_shade(f32(shore) / SHORE_SCALE, sd, slope_of(flags), w, frame.time_ms, detail));
        }
    }
    if plume.x > 0.0 {
        let fresh = mix(c, vec3<f32>(0.09, 0.37, 0.44), 0.65 * plume.x);
        let blend = select(1.0, 1.0 - sstep(120.0, 254.0, f32(shore)), is_river);
        let jet = mix(fresh * (1.0 + plume.y), vec3<f32>(0.90, 0.97, 0.98), plume.w);
        c = mix(c, jet, fw * blend);
    }
    if river.counts.z > 0u && piece.kind != 1u && alpha > 0.0 &&
       (is_river || plume.z > 0.0 || shore < 254u) {
        c = coastal_fall(c, vec2<f32>(px), run, frame.river_time_ms * 0.001);
    }
    return vec4<f32>(mix(under, c, alpha), 1.0 - piece.transparent);
}

// The sea once more over the submerged object pixels, after the objects
// (FrameRenderer::render's second sea pass): every sprite
// pixel the chunk build marked submerged (Chunk::submerged, per-pixel against the sea
// plane) gets the sea drawn over it again, so tall thin objects (pier poles) sink below
// the surface the same way in both styles - not just the ones object_in_water's
// column-foot heuristic happens to reach (WATER-SUBMERGED-1). Original: the sea sprite
// over the object, without the open-water fade (unchanged). Enhanced: object_in_water
// still owns the foam line at the contact, so this pass only shades (never adds foam)
// and blends with a capped alpha - soft, not a hard sprite cutout - to avoid double
// fading the same pixel twice.
@fragment
fn sea_submerged_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    if (chunk.flags & 68u) != 68u || piece.kind != 0u {
        discard;
    }
    let px = scene_px(pos);
    if in_patch_rect(px) {
        discard;
    }
    let local = chunk_local(px);
    if textureLoad(submerged_tex, local, 0).r == 0u {
        discard;
    }
    let f = textureLoad(field_tex, local, 0);
    if f.r == 0u || (f.a & 1u) == 0u {
        discard;
    }
    if frame.enhanced != 0u {
        // Enhanced's own shading, not Original's dithered sea sprite: the checkerboard
        // pattern (below) only covers about half of any given area by design (the
        // classic look), which would halve this pass's coverage here for no reason -
        // every submerged pixel sinks, not every other one.
        let shaded = sea_shade(pos, true);
        return vec4<f32>(shaded.rgb, 0.7 * (1.0 - piece.transparent));
    }
    let sprite = original_sprite(px);
    if sprite.a == 0.0 {
        discard;
    }
    return vec4<f32>(sprite.rgb, sprite.a * (1.0 - piece.transparent));
}

// ---- The original water's own programs (GpuLimits::original_programs) ----
// sea_fs, objects_fs and sea_submerged_fs carry the whole wave and river simulation, and mobile
// GPUs pay for its size (registers, threads) even when a uniform switches it off. These draw the
// same picture as they do with frame.enhanced == 0 and never reach sea_shade.
fn original_filled(px: vec2<i32>) -> vec3<f32> {
    let pi = pattern_px(px);
    if (frame.sea_smooth_layer & SEA_SMOOTH_ORIGINAL) == 0u {
        return textureLoad(sea_filled, pi, frame.steps.x, 0).rgb;
    }
    let n = frame.sea_smooth_layer & ~(SEA_SMOOTH_ORIGINAL | SEA_SMOOTHED_ONLY);
    if n != 0u || (frame.sea_smooth_layer & SEA_SMOOTHED_ONLY) != 0u {
        return unpremultiply(mix(textureLoad(sea_filled, pi, frame.steps.x + n, 0),
                                 textureLoad(sea_filled, pi, frame.steps.y + n, 0), frame.frac)).rgb;
    }
    return unpremultiply(mix(smoothed_filled(px, frame.steps.x),
                             smoothed_filled(px, frame.steps.y), frame.frac)).rgb;
}

@fragment
fn sea_original_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    let px = scene_px(pos);
    var cover = 255u;
    if (chunk.flags & 4u) != 0u {
        let f = textureLoad(field_tex, chunk_local(px), 0);
        cover = select(0u, f.r, (f.a & 1u) != 0u);
    }
    let opacity = 1.0 - piece.transparent;
    if cover == 255u {
        return vec4<f32>(original_filled(px), opacity); // open sea hides what lies under it
    }
    let under = textureLoad(under_tex, vec2<i32>(floor(pos.xy)), 0).rgb;
    if cover == 0u {
        return vec4<f32>(under, opacity);
    }
    let sprite = original_sprite(px);
    let c = under * (1.0 - sprite.a) + sprite.rgb * sprite.a;
    return vec4<f32>(mix(c, original_filled(px), f32(cover - 1u) / 254.0), opacity);
}

// sea_original_fs for a pass that already holds the ground (GpuLimits::tile_gpu): the same mix as a
// premultiplied colour, so that blending does what reading under_tex did. No fading chunks.
@fragment
fn sea_original_over_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    let px = scene_px(pos);
    var cover = 255u;
    if (chunk.flags & 4u) != 0u {
        let f = textureLoad(field_tex, chunk_local(px), 0);
        cover = select(0u, f.r, (f.a & 1u) != 0u);
    }
    if cover == 0u {
        return vec4<f32>(0.0);
    }
    let filled = original_filled(px);
    if cover == 255u {
        return vec4<f32>(filled, 1.0);
    }
    let sprite = original_sprite(px);
    let k = f32(cover - 1u) / 254.0;
    return vec4<f32>(sprite.rgb * (sprite.a * (1.0 - k)) + filled * k,
                     1.0 - (1.0 - sprite.a) * (1.0 - k));
}

// GpuLimits::bake_sea: the pattern's two pictures of this frame, made once for one period of the
// pattern, so that a pixel of the sea is one read (two along a coast) without any blending of steps.
@group(3) @binding(12) var baked_sprite: texture_2d<f32>; // premultiplied
@group(3) @binding(13) var baked_filled: texture_2d<f32>;
@group(3) @binding(14) var baked_smp: sampler; // nearest, repeating

struct BakedSea {
    @location(0) sprite: vec4<f32>,
    @location(1) filled: vec4<f32>,
}

@fragment
fn sea_bake_fs(@builtin(position) pos: vec4<f32>) -> BakedSea {
    let px = vec2<i32>(floor(pos.xy));
    return BakedSea(premul(original_sprite(px)), vec4<f32>(original_filled(px), 1.0));
}

fn baked_uv(px: vec2<i32>) -> vec2<f32> {
    return (vec2<f32>(px) + 0.5) / vec2<f32>(frame.pattern_size);
}

// Water without any land in the chunk: opaque.
@fragment
fn sea_baked_open_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    return vec4<f32>(textureSampleLevel(baked_filled, baked_smp, baked_uv(scene_px(pos)), 0.0).rgb, 1.0);
}

// sea_original_over_fs from the baked pictures, for a chunk with a sea field.
@fragment
fn sea_baked_over_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    let px = scene_px(pos);
    let f = textureLoad(field_tex, chunk_local(px), 0);
    let cover = select(0u, f.r, (f.a & 1u) != 0u);
    if cover == 0u {
        return vec4<f32>(0.0);
    }
    let uv = baked_uv(px);
    let filled = textureSampleLevel(baked_filled, baked_smp, uv, 0.0).rgb;
    if cover == 255u {
        return vec4<f32>(filled, 1.0);
    }
    let sprite = textureSampleLevel(baked_sprite, baked_smp, uv, 0.0);
    let k = f32(cover - 1u) / 254.0;
    return vec4<f32>(sprite.rgb * (1.0 - k) + filled * k, 1.0 - (1.0 - sprite.a) * (1.0 - k));
}

@fragment
fn objects_original_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    let px = scene_px(pos);
    if piece.kind == 0u && in_patch_rect(px) {
        discard;
    }
    var c: vec4<f32>;
    if frame.grid_step != 1.0 {
        var sum = vec4<f32>(0.0);
        for (var i = 0; i < 4; i = i + 1) {
            sum = sum + premul(textureLoad(objects_tex, chunk_local(scene_sample(pos, i)), 0));
        }
        c = unpremultiply(sum * 0.25);
    } else {
        c = textureLoad(objects_tex, chunk_local(px), 0);
    }
    if c.a == 0.0 {
        discard;
    }
    return vec4<f32>(c.rgb, c.a * (1.0 - piece.transparent));
}

@fragment
fn sea_submerged_original_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    if (chunk.flags & 68u) != 68u || piece.kind != 0u {
        discard;
    }
    let px = scene_px(pos);
    let local = chunk_local(px);
    if textureLoad(submerged_tex, local, 0).r == 0u || in_patch_rect(px) {
        discard;
    }
    let f = textureLoad(field_tex, local, 0);
    if f.r == 0u || (f.a & 1u) == 0u {
        discard;
    }
    let sprite = original_sprite(px);
    if sprite.a == 0.0 {
        discard;
    }
    return vec4<f32>(sprite.rgb, sprite.a * (1.0 - piece.transparent));
}

// ---- Dynamic objects patch (UI-GHOST-2) ----
// Group 2 bindings 2..5 keep clear of atlas (0) and piece (1), and share a
// reduced frame group (group 0 bindings 0..2) so pipeline texture counts stay <= 14.
struct PatchU {
    origin: vec2<i32>,
    size: vec2<i32>,
    has_base: u32,
    has_submerged: u32,
    _p0: u32,
    _p1: u32,
}
@group(2) @binding(2) var<uniform> patch_u: PatchU;
@group(2) @binding(3) var patch_objects: texture_2d<f32>;
@group(2) @binding(4) var patch_base: texture_2d<u32>;
@group(2) @binding(5) var patch_submerged: texture_2d<u32>;

@group(2) @binding(6) var patch_obj_depth: texture_2d<u32>;

@vertex
fn patch_vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4<f32> {
    return to_clip(vec2<f32>(patch_u.origin) + quad_corner(i) * vec2<f32>(patch_u.size));
}

@fragment
fn patch_objects_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    let px = scene_px(pos);
    let local = px - chunk.origin;
    let ch_sz = select(vec2<i32>(chunk.size), vec2<i32>(frame.view_size), (chunk.flags & 0x10000u) != 0u);
    if local.x < 0 || local.y < 0 || local.x >= ch_sz.x || local.y >= ch_sz.y {
        discard;
    }
    let p_local = px - patch_u.origin;
    if p_local.x < 0 || p_local.y < 0 || p_local.x >= patch_u.size.x || p_local.y >= patch_u.size.y {
        discard;
    }
    var c: vec4<f32>;
    if frame.grid_step != 1.0 {
        var sum = vec4<f32>(0.0);
        for (var i = 0; i < 4; i = i + 1) {
            let q = clamp(scene_sample(pos, i) - patch_u.origin, vec2<i32>(0),
                          patch_u.size - vec2<i32>(1));
            sum = sum + premul(textureLoad(patch_objects, q, 0));
        }
        c = unpremultiply(sum * 0.25);
    } else {
        c = textureLoad(patch_objects, p_local, 0);
    }
    if c.a == 0.0 {
        discard;
    }
    if frame.enhanced != 0u && frame.objects_water != 0.0 && patch_u.has_base != 0u &&
       (chunk.flags & 4u) != 0u {
        let b = textureLoad(patch_base, p_local, 0).r;
        return shade_object_in_water(c, local, px, pos, b, false, 1.0, 1.0);
    }
    return c;
}

// The patch's static object depth replaces the chunks' inside its rect (terrain target masked).
@fragment
fn patch_depth_fs(@builtin(position) pos: vec4<f32>) -> TerrainOut {
    let p_local = scene_px(pos) - patch_u.origin;
    if p_local.x < 0 || p_local.y < 0 || p_local.x >= patch_u.size.x || p_local.y >= patch_u.size.y {
        discard;
    }
    let od = textureLoad(patch_obj_depth, p_local, 0).r;
    return TerrainOut(vec4<u32>(0u, 0u, 0u, 0u), vec4<u32>(od, 0u, 0u, 0u));
}

@fragment
fn patch_submerged_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    // shortcut: no sea over submerged pixels inside a ghost patch in enhanced water (needs 17
    // sampled textures + piece/river bindings), fixed by the direct passes in RENDER-DIRECT-3 (OQ-775).
    if frame.enhanced != 0u || patch_u.has_submerged == 0u || (chunk.flags & 4u) == 0u {
        discard;
    }
    let px = scene_px(pos);
    let local = px - chunk.origin;
    let ch_sz = select(vec2<i32>(chunk.size), vec2<i32>(frame.view_size), (chunk.flags & 0x10000u) != 0u);
    if local.x < 0 || local.y < 0 || local.x >= ch_sz.x || local.y >= ch_sz.y {
        discard;
    }
    let p_local = px - patch_u.origin;
    if p_local.x < 0 || p_local.y < 0 || p_local.x >= patch_u.size.x || p_local.y >= patch_u.size.y {
        discard;
    }
    if textureLoad(patch_submerged, p_local, 0).r == 0u {
        discard;
    }
    let f = textureLoad(field_tex, local, 0);
    if f.r == 0u || (f.a & 1u) == 0u {
        discard;
    }
    let sprite = original_sprite(px);
    if sprite.a == 0.0 {
        discard;
    }
    return vec4<f32>(sprite.rgb, sprite.a);
}

// ---- Sprites (water objects) from the atlas ----

@group(2) @binding(0) var atlas: texture_2d_array<f32>;
@group(2) @binding(1) var atlas_z: texture_2d_array<u32>;

struct SpriteOut {
    @builtin(position) pos: vec4<f32>,
    // Atlas texel of the quad's top-left corner, layer, shadow flag.
    @location(0) @interpolate(flat) src: vec2<i32>,
    @location(1) @interpolate(flat) dst: vec2<i32>,
    @location(2) @interpolate(flat) layer_shadow: vec2<u32>,
    @location(3) @interpolate(flat) size: vec2<u32>,
    // A frame reduced by 2^shift (frame_size != 0): the frame's size and the source pixels
    // before its first row/column in the first output pixel (see sprite_fs).
    @location(4) @interpolate(flat) frame_size: vec2<u32>,
    @location(5) @interpolate(flat) off: vec2<u32>,
    @location(6) @interpolate(flat) opacity: f32,
    // Drawn smaller than it is; frame_size is the frame's size (see sprite_scaled).
    @location(7) @interpolate(flat) scaled: u32,
    // Hoisted per-ship water elevation & pitch slope (lift, slope) computed once per vertex.
    @location(8) @interpolate(flat) ship_wave: vec2<f32>,
}

@vertex
fn sprite_vs(
    @builtin(vertex_index) i: u32,
    @location(0) dst: vec2<i32>,
    @location(1) size: vec2<u32>,
    @location(2) src: vec2<u32>,
    @location(3) layer_shadow: vec2<u32>,
) -> SpriteOut {
    var out: SpriteOut;
    // Ordinary instances have 0 in the high halves of size and src.
    let dsize = size & vec2<u32>(0xFFFFu, 0xFFFFu);
    var qdst = vec2<f32>(dst);
    var qsize = vec2<f32>(dsize);
    if (layer_shadow.y & 32u) != 0u && (size.x >> 16u) == 0u {
        let pad = ceil(36.0 * frame.raise / 32.0) + 2.0;
        qdst.y = qdst.y - pad;
        qsize.y = qsize.y + 2.0 * pad;
    }
    out.pos = to_clip(qdst + quad_corner(i) * qsize);
    out.src = vec2<i32>(src & vec2<u32>(0xFFFFu, 0xFFFFu));
    out.dst = dst;
    out.layer_shadow = vec2<u32>(layer_shadow.x & 0xFFFFu, layer_shadow.y);
    out.opacity = 1.0 - f32((layer_shadow.x >> 16u) & 0xFFu) / 255.0;
    out.scaled = layer_shadow.x >> 24u;
    out.size = dsize;
    out.frame_size = size >> vec2<u32>(16u, 16u);
    out.off = src >> vec2<u32>(16u, 16u);
    var lift = 0.0;
    var slope = 0.0;
    if (layer_shadow.y & 0x20000u) != 0u && frame.enhanced != 0u && frame.ship_water != 0.0 {
        let s = frame.tile_h / 42.0;
        let anchor_y = f32(layer_shadow.y >> 18u);
        let half = f32(dsize.x) / 3.0;
        let centre = vec2<f32>(f32(dst.x) + f32(dsize.x) * 0.5, f32(dst.y) + anchor_y);
        if frame.fluid_on != 0u {
            let a = surface_px(centre - vec2<f32>(half, 0.0));
            let b = surface_px(centre + vec2<f32>(half, 0.0));
            lift = surface_px(centre);
            slope = (b - a) / max(2.0 * half, 1.0);
        } else {
            lift = 1.0 * s * sin(frame.time_ms * 6.2831853 / PERIOD_MS + centre.x * 0.013 + centre.y * 0.021);
        }
    }
    out.ship_wave = vec2<f32>(lift, slope);
    return out;
}

// ---- Ships in the water (enhanced water only; not in the original) ----
// The ship frames show the whole hull down to the keel and lie on the water
// like a picture. Enhanced water sinks the lowest band of the hull: per
// pixel column the keel line is the lowest opaque pixel (rows above
// SHIP_BAND over the frame anchor, i.e. rigging and bowsprit, never count);
// hull pixels less than the draft above it are under water (tinted towards
// the water below and faded into the sea), a foam line marks the waterline.
// The waterline moves with the sea: with the wave simulation the ship rises
// and falls with the surface elevation at its position and pitches with the
// slope between bow and stern; without it a slow analytic swell. Tuning
// (pixels at zoom group 0, scaled with the tile height), not evidence.
const SHIP_DRAFT: f32 = 6.0;
const SHIP_BAND: f32 = 40.0;
const SHIP_FADE: f32 = 3.0;
const SHIP_FOAM: f32 = 1.4;
const SHIP_SKIRT: f32 = 3.0;

// The lowest opaque row of column x of the frame at or below row y; -1 if
// none.
fn ship_keel(src: vec2<i32>, layer: u32, x: i32, y: i32, h: i32) -> i32 {
    for (var r = h - 1; r >= y; r--) {
        if textureLoad(atlas, src + vec2<i32>(x, r), layer, 0).a > 0.0 {
            return r;
        }
    }
    return -1;
}

// Surface elevation (pixels, up) at scene pixel p: the simulated surface
// where the wave window covers it, else 0.
fn surface_px(p: vec2<f32>) -> f32 {
    let w = tile_pos(vec2<f32>(p.x, p.y + frame.raise));
    if !fluid_inside(w) {
        return 0.0;
    }
    // HEIGHT units to pixels: frame.raise is kSeaLevel (32) units.
    return clamp(fluid_sample(w).s.x, -4.0, 4.0) * frame.raise / 32.0;
}

fn ship_in_water(c: vec4<f32>, in: SpriteOut, local: vec2<i32>) -> vec4<f32> {
    let s = frame.tile_h / 42.0;
    let anchor_y = f32(in.layer_shadow.y >> 18u);
    if f32(local.y) < anchor_y - SHIP_BAND * s {
        return c;
    }
    let layer = in.layer_shadow.x;
    let h = i32(in.size.y);
    // Pixels below the hull (transparent): only a short fade under the keel.
    var keel = -1;
    var below = 0.0;
    if c.a == 0.0 {
        let reach = i32(ceil(SHIP_SKIRT * s));
        for (var r = local.y - 1; r >= max(local.y - reach, 0); r--) {
            if textureLoad(atlas, in.src + vec2<i32>(local.x, r), layer, 0).a > 0.0 {
                keel = r;
                break;
            }
        }
        if keel < 0 {
            return c;
        }
        below = f32(local.y - keel);
    } else {
        keel = ship_keel(in.src, layer, local.x, local.y, h);
        if keel < 0 {
            return c;
        }
    }
    let above_keel = f32(keel - local.y);
    let t = frame.time_ms;
    // Bow and stern a third of the frame width either side of the anchor (sampled once in sprite_vs).
    let half = f32(in.size.x) / 3.0;
    let lift = in.ship_wave.x;
    let slope = in.ship_wave.y;
    let fx = f32(local.x);
    let x = fx - f32(in.size.x) * 0.5;
    let ripple = s * (0.5 * sin(fx * 0.35 / s + t * 0.0021) + 0.3 * sin(fx * 0.9 / s - t * 0.0033));
    let draft = SHIP_DRAFT * s;
    // The hull rides the long wave. A ship's own wake can move the sampled
    // surface farther than the entire draft, especially as it comes to rest.
    // Keep the relative motion at the waterline, with a soft limit at one
    // third of the draft. Do not extrapolate pitch past the two samples.
    var immersion = draft + lift + ripple;
    if frame.fluid_on != 0u {
        let excursion = lift + slope * clamp(x, -half, half) + ripple;
        let travel = draft / 3.0;
        immersion = draft + travel * excursion * inverseSqrt(travel * travel + excursion * excursion);
    }
    let d = immersion - above_keel;
    let water = textureLoad(under_tex, vec2<i32>(floor(in.pos.xy)), 0).rgb;
    let foam_col = vec3<f32>(0.90, 0.95, 0.98);
    // Foam patches: noise along the hull, drifting with time.
    let n = noise3(fx * 0.5 / s, f32(local.y) * 0.25 / s + t * 0.0012, t * 0.0021);
    if c.a == 0.0 {
        // Under the keel: a little broken foam fading out, so the sunken
        // hull has no hard lower edge.
        let f = (1.0 - below / (SHIP_SKIRT * s)) * sstep(0.45, 0.8, n) * 0.35;
        return vec4<f32>(foam_col, f);
    }
    var rgb = c.rgb;
    var a = c.a;
    if d > 0.0 {
        // Under water: tinted towards the water and faded into the sea, with
        // light ripples near the surface.
        let k = 1.0 - exp(-d / (SHIP_FADE * s));
        rgb = mix(rgb, water * 0.85, 0.6 * k);
        let wave = 0.5 + 0.5 * sin(fx * 0.6 / s + t * 0.004 + 3.0 * n);
        rgb = mix(rgb, foam_col, 0.18 * wave * (1.0 - sstep(0.0, draft, d)));
        a = a * (1.0 - 0.92 * k);
    }
    // The waterline: broken foam, strongest at the surface.
    let fw = 1.0 - sstep(0.0, SHIP_FOAM * s, abs(d - 0.3 * s));
    let foam = fw * sstep(0.3, 0.7, n);
    rgb = mix(rgb, foam_col, 0.7 * foam);
    a = max(a, 0.8 * foam * c.a);
    return vec4<f32>(rgb, a);
}

// A frame of the built ancestor reduced by R = 2^shift (frame_size.x != 0): output pixel `local` covers the
// frame pixels [local * R - off, local * R - off + R) per axis (transparent outside the
// frame). The mean of the R x R pixels, premultiplied by alpha; for R > 8, 8 x 8
// samples spread over the footprint. A shadow frame has a constant colour and the
// coverage of its non-transparent pixels as alpha.
fn sprite_reduced(in: SpriteOut, local: vec2<i32>) -> vec4<f32> {
    let r = 1i << ((in.layer_shadow.y >> 18u) & 15u);
    let n = min(r, 8i);
    let origin = local * r - vec2<i32>(in.off);
    let fsize = vec2<i32>(in.frame_size);
    var rgb = vec3<f32>(0.0);
    var alpha = 0.0;
    var covered = 0.0;
    for (var j = 0i; j < n; j = j + 1i) {
        for (var i = 0i; i < n; i = i + 1i) {
            let p = origin + vec2<i32>((2i * i + 1i) * r / (2i * n), (2i * j + 1i) * r / (2i * n));
            if p.x < 0 || p.y < 0 || p.x >= fsize.x || p.y >= fsize.y {
                continue;
            }
            let c = textureLoad(atlas, in.src + p, in.layer_shadow.x, 0);
            rgb = rgb + c.rgb * c.a;
            alpha = alpha + c.a;
            covered = covered + select(0.0, 1.0, c.a > 0.0);
        }
    }
    if alpha == 0.0 {
        discard;
    }
    let count = f32(n * n);
    if (in.layer_shadow.y & 1u) != 0u {
        // iso::SHADOW: 37.5 % black, over the covered share of the output pixel.
        return vec4<f32>(0.0, 0.0, 0.0, 96.0 / 255.0 * covered / count);
    }
    return vec4<f32>(rgb / alpha, alpha / count);
}

// A frame drawn scaled: premultiplied bilinear when upscaling (ratio < 1), or premultiplied box
// average of up to 8 x 8 samples when downscaling (ratio >= 1).
fn sprite_scaled(in: SpriteOut, local: vec2<i32>) -> vec4<f32> {
    let ratio = vec2<f32>(in.frame_size) / vec2<f32>(in.size);
    if ratio.x < 1.0 || ratio.y < 1.0 {
        let p = (vec2<f32>(local) + 0.5) * ratio - 0.5;
        let f = fract(p);
        let p0 = vec2<i32>(floor(p));
        let hi = vec2<i32>(in.frame_size) - vec2<i32>(1);
        let i0 = clamp(p0, vec2<i32>(0), hi);
        let i1 = clamp(p0 + vec2<i32>(1), vec2<i32>(0), hi);
        let c00 = textureLoad(atlas, in.src + vec2<i32>(i0.x, i0.y), in.layer_shadow.x, 0);
        let c10 = textureLoad(atlas, in.src + vec2<i32>(i1.x, i0.y), in.layer_shadow.x, 0);
        let c01 = textureLoad(atlas, in.src + vec2<i32>(i0.x, i1.y), in.layer_shadow.x, 0);
        let c11 = textureLoad(atlas, in.src + vec2<i32>(i1.x, i1.y), in.layer_shadow.x, 0);
        let m = mix(
            mix(vec4<f32>(c00.rgb * c00.a, c00.a), vec4<f32>(c10.rgb * c10.a, c10.a), f.x),
            mix(vec4<f32>(c01.rgb * c01.a, c01.a), vec4<f32>(c11.rgb * c11.a, c11.a), f.x),
            f.y);
        return vec4<f32>(m.rgb / max(m.a, 1e-6), m.a);
    }
    let n = clamp(i32(ceil(max(ratio.x, ratio.y))), 2i, 8i);
    var rgb = vec3<f32>(0.0);
    var alpha = 0.0;
    for (var j = 0i; j < n; j = j + 1i) {
        for (var i = 0i; i < n; i = i + 1i) {
            let p = (vec2<f32>(local) + (vec2<f32>(f32(i), f32(j)) + 0.5) / f32(n)) * ratio;
            let c = textureLoad(atlas, in.src + vec2<i32>(p), in.layer_shadow.x, 0);
            rgb = rgb + c.rgb * c.a;
            alpha = alpha + c.a;
        }
    }
    return vec4<f32>(rgb / max(alpha, 1e-6), alpha / f32(n * n));
}

@fragment
fn sprite_fs(in: SpriteOut) -> @location(0) vec4<f32> {
    var local = scene_px(in.pos) - in.dst;
    if in.frame_size.x != 0u && in.scaled == 0u {
        let reduced = sprite_reduced(in, local);
        return vec4<f32>(reduced.rgb, reduced.a * in.opacity);
    }
    let flags = in.layer_shadow.y;
    var fig_h64_override = -1;
    var ghost_shade = 1.0;
    var covered = 1.0; // share of the pixel, for shadows
    var c: vec4<f32>;
    if (flags & 32u) != 0u {
        let vp = vec2<i32>(floor(in.pos.xy));
        let tdim = vec2<i32>(textureDimensions(terrain_view));
        let t = textureLoad(terrain_view, vp, 0).r;
        var frac = 0u;
        if t != 0xFFFFu {
            let lq8 = i32(round(256.0 * frame.raise / 32.0));
            let h_ref64 = i32((flags >> 8u) & 0xFFu) * 64;
            let raw_dh64 = i32(t) - h_ref64;
            if abs(raw_dh64) > 2304 {
                discard;
            }
            let dh64 = clamp(raw_dh64, -2304, 2304);
            let q14 = dh64 * lq8;
            local.y = local.y + (q14 >> 14u);
            frac = u32((q14 >> 10u) & 15);
            fig_h64_override = i32(t);
            let tl = select(0xFFFFu, textureLoad(terrain_view, vp + vec2<i32>(-1, 0), 0).r, vp.x > 0);
            let tr = select(0xFFFFu, textureLoad(terrain_view, vp + vec2<i32>(1, 0), 0).r, vp.x + 1 < tdim.x);
            let tu = select(0xFFFFu, textureLoad(terrain_view, vp + vec2<i32>(0, -1), 0).r, vp.y > 0);
            let td = select(0xFFFFu, textureLoad(terrain_view, vp + vec2<i32>(0, 1), 0).r, vp.y + 1 < tdim.y);
            let hl = tl != 0xFFFFu;
            let hr = tr != 0xFFFFu;
            let hu = tu != 0xFFFFu;
            let hd = td != 0xFFFFu;
            let ti32 = i32(t);
            let gx = select(select(select(0, 2 * (ti32 - i32(tl)), hl), 2 * (i32(tr) - ti32), hr),
                            i32(tr) - i32(tl), hl && hr);
            let gy = select(select(select(0, 2 * (ti32 - i32(tu)), hu), 2 * (i32(td) - ti32), hd),
                            i32(td) - i32(tu), hu && hd);
            let step = max(i32(round(frame.grid_step * 256.0)), 1);
            let sx_q4 = ((clamp(gx, -16384, 16384) * 256 / step) * lq8) >> 10u;
            let sy_q4 = ((clamp(gy, -16384, 16384) * 256 / step) * lq8) >> 10u;
            let delta = clamp((-(sx_q4 + 2 * sy_q4)) >> 1u, -60, 20);
            ghost_shade = f32(256 + delta) / 256.0;
        }
        if local.x < 0 || local.x >= i32(in.size.x) {
            discard;
        }
        let c0 = select(vec4<f32>(0.0), textureLoad(atlas, in.src + local, in.layer_shadow.x, 0),
                        local.y >= 0 && local.y < i32(in.size.y));
        let c1 = select(vec4<f32>(0.0),
                        textureLoad(atlas, in.src + vec2<i32>(local.x, local.y + 1), in.layer_shadow.x, 0),
                        frac != 0u && local.y + 1 >= 0 && local.y + 1 < i32(in.size.y));
        if frac == 0u {
            c = c0;
        } else if c0.a > 0.0 && c1.a > 0.0 {
            c = mix(c0, c1, f32(frac) / 16.0);
        } else {
            c = select(c0, c1, frac >= 8u);
        }
        c = vec4<f32>(min(c.rgb * ghost_shade, vec3<f32>(1.0)), c.a);
    } else if in.scaled != 0u {
        c = sprite_scaled(in, local);
    } else if frame.grid_step != 1.0 {
        let hi = vec2<i32>(in.size) - vec2<i32>(1);
        var sum = vec4<f32>(0.0);
        covered = 0.0;
        for (var i = 0; i < 4; i = i + 1) {
            let q = clamp(scene_sample(in.pos, i) - in.dst, vec2<i32>(0), hi);
            let s = textureLoad(atlas, in.src + q, in.layer_shadow.x, 0);
            sum = sum + premul(s);
            covered = covered + select(0.0, 0.25, s.a > 0.0);
        }
        c = unpremultiply(sum * 0.25);
        local = clamp(local, vec2<i32>(0), hi);
    } else {
        c = textureLoad(atlas, in.src + local, in.layer_shadow.x, 0);
    }
    // With bit 1 it is a building ghost, where 0x20000 means amber.
    if (flags & 0x20002u) == 0x20000u && frame.enhanced != 0u && frame.ship_water != 0.0 {
        // Ships & boats in enhanced water: also adds translucent foam under the keel;
        // fall through so depth-tested water units still occlude against obj_depth_view.
        c = ship_in_water(c, in, local);
    }
    if (flags & 0x8000u) != 0u && c.a > 0.0 {
        // Underwater marine wildlife (whales/orcas/dolphins/fish): tint toward ocean color and
        // attenuate opacity with gentle wave caustics so creatures swim beneath the sea surface.
        let vp_m = vec2<i32>(floor(in.pos.xy));
        let under_w = textureLoad(under_tex, vp_m, 0).rgb;
        let lum = dot(c.rgb, vec3<f32>(0.299, 0.587, 0.114));
        let depth_tint =
            select(vec3<f32>(0.06, 0.22, 0.36), under_w * 0.88, frame.enhanced != 0u);
        let t_m = frame.time_ms * 0.0022;
        let caustic =
            0.5 + 0.5 * sin(in.pos.x * 0.08 + t_m + sin(in.pos.y * 0.09 - t_m * 0.7));
        let sub_k = mix(0.62, 0.42, smoothstep(0.55, 0.95, lum));
        var rgb_m = mix(c.rgb, depth_tint, sub_k);
        rgb_m = mix(rgb_m, vec3<f32>(0.55, 0.78, 0.92), 0.12 * caustic);
        c = vec4<f32>(rgb_m, c.a * mix(0.56, 0.72, smoothstep(0.60, 0.95, lum)));
    }
    if c.a == 0.0 {
        discard;
    }
    if (flags & 4u) != 0u {
        // Grounded land figure occlusion against static upright 3D buildings/trees (depth.hpp):
        // bit 2 enables test, bits 8-15 = figure terrain HEIGHT, bits 18-31 = frame anchor_y.
        let vp = vec2<i32>(floor(in.pos.xy));
        let obj_front = textureLoad(obj_depth_view, vp, 0).r;
        if obj_front != 0u {
            let t = textureLoad(terrain_view, vp, 0).r;
            let th_i = select(i32(t), 0, t == 0xFFFFu);
            let fig_h64 = select(
                select(i32((flags >> 8u) & 0xFFu) * 64, i32(in.off.x), (flags & 64u) != 0u),
                fig_h64_override, fig_h64_override >= 0);
            let l = frame.river_lambda;
            let d_ca = 65536.0 * 15.50777765824 / frame.tile_h;
            let d_cb = 1024.0 * (2.0 * 15.50777765824 * l / frame.tile_h + 0.49696304128);
            let d_sv = select(0.0, 65536.0 * 0.49696304128 / l, l > 0.0);
            let anchor_y = i32(flags >> 18u);
            // Bit 0 (shadow) and bit 4 (flat ground-plane decal) sit on terrain (dy = 0).
            // Clamp dy >= 0 so front-stepping feet never plunge underground behind roadside bushes,
            // and add +128 D256 (0.5 u16) ground-contact tie epsilon.
            let dy = select(max(0.0, f32(anchor_y - local.y)), 0.0, (flags & 17u) != 0u);
            let tie_eps = select(128.0, 384.0, (flags & 32u) != 0u);
            let fig_front =
                (d_ca * (2.0 * dy) + d_cb * f32(fig_h64 - th_i) + d_sv * dy) / 256.0 + tie_eps;
            if f32(obj_front) * 16.0 > fig_front {
                discard;
            }
        }
    }
    if (flags & 8u) != 0u {
        // Upright animated building overlay (furnaces, windmill sails, chimney smoke, waving flags):
        // test against both terrain height and foreground 3D objects in obj_depth_view using
        // per-pixel signed Z (bit 7 = Class::Z) or vertical ramp (Class::V), preserving own-parent
        // pixels via the same 384 D256 tie tolerance as building_hl_fs.
        let vp = vec2<i32>(floor(in.pos.xy));
        let t = textureLoad(terrain_view, vp, 0).r;
        let anchor_y = i32(flags >> 18u);
        let dy_signed = f32(anchor_y - local.y);
        let dy_pos = max(0.0, dy_signed);
        let rise_h = dy_pos * 32.0 / max(frame.raise, 1.0);
        if t != 0xFFFFu && f32(t) / 64.0 > f32((flags >> 8u) & 0xFFu) + rise_h + 10.0 {
            discard;
        }
        let obj_front = textureLoad(obj_depth_view, vp, 0).r;
        if obj_front != 0u {
            let th_i = select(i32(t), 0, t == 0xFFFFu);
            let obj_h64 = i32((flags >> 8u) & 0xFFu) * 64;
            let l = frame.river_lambda;
            let d_ca = 65536.0 * 15.50777765824 / frame.tile_h;
            let d_cb = 1024.0 * (2.0 * 15.50777765824 * l / frame.tile_h + 0.49696304128);
            var anim_front: f32;
            if (flags & 128u) != 0u {
                let zb = textureLoad(atlas_z, in.src + local, in.layer_shadow.x, 0).r;
                let sz = f32(bitcast<i32>(zb << 24u) >> 24u);
                let th_orig = 41.2402 * (frame.tile_w / 84.0);
                let d_sz_corr =
                    65536.0 * 2.0 * 15.50777765824 * (1.0 / max(th_orig, 1.0) - 1.0 / frame.tile_h);
                anim_front = (d_ca * (2.0 * dy_signed) + d_cb * f32(obj_h64 - th_i) +
                              d_sz_corr * dy_signed) / 256.0 - 256.0 * sz;
            } else {
                let d_sv = select(0.0, 65536.0 * 0.49696304128 / l, l > 0.0);
                anim_front =
                    (d_ca * (2.0 * dy_pos) + d_cb * f32(obj_h64 - th_i) + d_sv * dy_pos) / 256.0;
            }
            if f32(obj_front) * 16.0 > anim_front + 384.0 {
                discard;
            }
        }
    }
    if (flags & 0x10000u) != 0u {
        // scene::RIVER_TOLERANCE; depth test against the terrain.
        let t = textureLoad(terrain_view, vec2<i32>(floor(in.pos.xy)), 0).r;
        if t != 0xFFFFu && f32(t) / 64.0 > f32((flags >> 8u) & 0xFFu) + 10.0 {
            discard;
        }
    }
    if (flags & 1u) != 0u {
        // iso::SHADOW: 37.5 % black.
        return vec4<f32>(0.0, 0.0, 0.0, 96.0 / 255.0 * in.opacity * covered);
    }
    if (flags & 2u) != 0u {
        // Placement preview ghost: bit 1 = valid translucent ghost (72% alpha; 90% for draped
        // roads matching HE's crisp Feldweg preview), bit 1 + bit 7 = invalid terrain red ghost,
        // bit 1 + bit 17 = valid terrain but missing gold/materials amber-gold ghost.
        if (flags & 128u) != 0u {
            return vec4<f32>(mix(c.rgb, vec3<f32>(1.0, 0.20, 0.16), 0.52), c.a * 0.65);
        }
        if (flags & 0x20000u) != 0u {
            return vec4<f32>(mix(c.rgb, vec3<f32>(1.0, 0.72, 0.12), 0.52), c.a * 0.76);
        }
        let ghost_a = select(0.72, 0.90, (flags & 32u) != 0u);
        return vec4<f32>(c.rgb, c.a * ghost_a);
    }
    return vec4<f32>(c.rgb, c.a * in.opacity);
}

// ---- Resample (T3, "Continuous zoom"): the composed scene
// grid onto the target at a scale. Its own group (3), unused by every other
// entry point, so no (group, binding) pair is shared. Reads with textureLoad
// only (the grid is an unfilterable-float texture), so the filters are done
// here; the arithmetic is the same on every adapter.
struct Scale {
    // Target pixels per grid pixel; the grid position of the target's left/top
    // edge; the filter (ResampleFilter); the grid's size; taps per axis (Box);
    // contrast-adaptive sharpen strength (0 = disabled).
    scale: f32,
    off_x: f32,
    off_y: f32,
    mode: u32,
    src_w: u32,
    src_h: u32,
    taps: u32,
    sharpen: f32,
};
@group(3) @binding(0) var<uniform> scale_u: Scale;
@group(3) @binding(1) var scale_src: texture_2d<f32>;

@vertex
fn scale_vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4<f32> {
    // One triangle over the whole target: (0, 0), (2, 0), (0, 2) in unit space.
    let p = vec2<f32>(f32((i << 1u) & 2u), f32(i & 2u));
    return vec4<f32>(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);
}

fn scale_texel(p: vec2<i32>) -> vec4<f32> {
    let c = clamp(p, vec2<i32>(0, 0), vec2<i32>(i32(scale_u.src_w) - 1, i32(scale_u.src_h) - 1));
    return textureLoad(scale_src, c, 0);
}

fn scale_bilerp(src: vec2<f32>) -> vec4<f32> {
    let f = src - vec2<f32>(0.5, 0.5);
    let i0 = vec2<i32>(floor(f));
    let t = f - floor(f);
    let a = mix(scale_texel(i0), scale_texel(i0 + vec2<i32>(1, 0)), t.x);
    let b = mix(scale_texel(i0 + vec2<i32>(0, 1)), scale_texel(i0 + vec2<i32>(1, 1)), t.x);
    return mix(a, b, t.y);
}

fn scale_sample(src: vec2<f32>) -> vec4<f32> {
    if scale_u.mode == 1u {
        return scale_bilerp(src);
    }
    if scale_u.mode == 3u {
        // Area: the footprint [src - span / 2, src + span / 2] per axis; every grid
        // pixel it overlaps counts with the fraction of the footprint it covers.
        let span = 1.0 / scale_u.scale;
        let lo = src - vec2<f32>(0.5 * span);
        let hi = src + vec2<f32>(0.5 * span);
        let first = vec2<i32>(floor(lo));
        let last = max(vec2<i32>(ceil(hi)) - vec2<i32>(1, 1), first);
        var sum = vec4<f32>(0.0);
        var wsum = 0.0;
        for (var j = 0; j < 8; j = j + 1) {
            let y = first.y + j;
            if y > last.y {
                break;
            }
            let wy = (min(hi.y, f32(y + 1)) - max(lo.y, f32(y))) / span;
            for (var i = 0; i < 8; i = i + 1) {
                let x = first.x + i;
                if x > last.x {
                    break;
                }
                let wx = (min(hi.x, f32(x + 1)) - max(lo.x, f32(x))) / span;
                sum = sum + scale_texel(vec2<i32>(x, y)) * (wx * wy);
                wsum = wsum + wx * wy;
            }
        }
        // 1 up to rounding, unless the footprint is wider than the 8 pixels read.
        return sum / max(wsum, 1e-6);
    }
    if scale_u.mode == 2u {
        // The output pixel covers 1 / scale grid pixels per axis around src.
        let n = i32(scale_u.taps);
        let span = 1.0 / scale_u.scale;
        var sum = vec4<f32>(0.0);
        for (var j = 0; j < n; j = j + 1) {
            for (var i = 0; i < n; i = i + 1) {
                let d = (vec2<f32>(f32(i), f32(j)) + vec2<f32>(0.5, 0.5)) / f32(n) - vec2<f32>(0.5, 0.5);
                sum = sum + scale_texel(vec2<i32>(floor(src + d * span)));
            }
        }
        return sum / f32(n * n);
    }
    return scale_texel(vec2<i32>(floor(src)));
}

fn catmull_weights(t: f32) -> vec4<f32> {
    let t2 = t * t;
    let t3 = t2 * t;
    return vec4<f32>(
        -0.5 * t + t2 - 0.5 * t3,
        1.0 - 2.5 * t2 + 1.5 * t3,
        0.5 * t + 2.0 * t2 - 1.5 * t3,
        -0.5 * t2 + 0.5 * t3
    );
}

// Phase-invariant anti-ringed 4x4 Catmull-Rom bicubic resample: eliminates the 2:1 bilinear/area
// sub-pixel contrast beat wave that radiates outward as an expanding ring during smooth zoom!
fn scale_bicubic(src: vec2<f32>) -> vec4<f32> {
    let f = src - vec2<f32>(0.5, 0.5);
    let i0 = vec2<i32>(floor(f));
    let t = f - floor(f);
    let wx = catmull_weights(t.x);
    let wy = catmull_weights(t.y);
    var sum = vec4<f32>(0.0);
    var c00 = vec4<f32>(0.0);
    var c10 = vec4<f32>(0.0);
    var c01 = vec4<f32>(0.0);
    var c11 = vec4<f32>(0.0);
    for (var j = -1; j <= 2; j = j + 1) {
        let t0 = scale_texel(i0 + vec2<i32>(-1, j));
        let t1 = scale_texel(i0 + vec2<i32>(0, j));
        let t2 = scale_texel(i0 + vec2<i32>(1, j));
        let t3 = scale_texel(i0 + vec2<i32>(2, j));
        if j == 0 {
            c00 = t1;
            c10 = t2;
        } else if j == 1 {
            c01 = t1;
            c11 = t2;
        }
        let row = t0 * wx.x + t1 * wx.y + t2 * wx.z + t3 * wx.w;
        var wj = wy.w;
        if j == -1 { wj = wy.x; }
        else if j == 0 { wj = wy.y; }
        else if j == 1 { wj = wy.z; }
        sum = sum + row * wj;
    }
    // Gentle anti-ringing clamp against the already-fetched 2x2 neighborhood (16 taps total).
    let lo = min(min(c00.rgb, c10.rgb), min(c01.rgb, c11.rgb)) - vec3<f32>(0.04);
    let hi = max(max(c00.rgb, c10.rgb), max(c01.rgb, c11.rgb)) + vec3<f32>(0.04);
    return vec4<f32>(clamp(sum.rgb, max(lo, vec3<f32>(0.0)), min(hi, vec3<f32>(1.0))),
                     clamp(sum.a, 0.0, 1.0));
}

@fragment
fn scale_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    // pos.xy is the target pixel's centre; src is its centre in grid pixels.
    let src = vec2<f32>(scale_u.off_x, scale_u.off_y) + pos.xy / scale_u.scale;
    // Bit-exact CPU parity path whenever sharpen == 0.0 (headless renders & tests).
    if scale_u.sharpen <= 0.0 || scale_u.mode == 0u {
        return scale_sample(src);
    }
    // Interactive fractional zoom path:
    // - Near-unity and upscaling (>= 0.78): anti-ringed Catmull-Rom bicubic (16 taps).
    // - Strong minification (< 0.78): exact coverage-weighted Area center + fast 4-tap bilinear
    //   CAS neighbors (cuts 45-80+ taps/px down to ~25-32 taps/px for weaker GPUs).
    if scale_u.scale >= 0.78 {
        return scale_bicubic(src);
    }
    let col = scale_sample(src);
    let step = 1.0 / scale_u.scale;
    let n = scale_bilerp(src + vec2<f32>(0.0, -step)).rgb;
    let s = scale_bilerp(src + vec2<f32>(0.0, step)).rgb;
    let w = scale_bilerp(src + vec2<f32>(-step, 0.0)).rgb;
    let e = scale_bilerp(src + vec2<f32>(step, 0.0)).rgb;
    let mn = min(col.rgb, min(min(n, s), min(w, e)));
    let mx = max(col.rgb, max(max(n, s), max(w, e)));
    let amp = sqrt(clamp(min(mn, vec3<f32>(1.0) - mx) / max(mx, vec3<f32>(1e-4)),
                         vec3<f32>(0.0), vec3<f32>(1.0)));
    let k = amp * (-0.10 * clamp(scale_u.sharpen, 0.0, 0.5));
    let sharp = clamp((col.rgb + (n + s + w + e) * k) / (vec3<f32>(1.0) + 4.0 * k),
                      vec3<f32>(0.0), vec3<f32>(1.0));
    return vec4<f32>(sharp, col.a);
}

// scale_bicubic for phones and tablets (GpuLimits::tile_gpu): the same Catmull-Rom curve from five
// filtered samples. The two middle weights of an axis fall into one sample between their pixels; the
// four corners, which have the smallest weights, are left out.
@group(3) @binding(2) var scale_smp: sampler;

@fragment
fn scale_fast_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    let src = vec2<f32>(scale_u.off_x, scale_u.off_y) + pos.xy / scale_u.scale;
    let c = floor(src - vec2<f32>(0.5)) + vec2<f32>(0.5); // centre of the upper left middle pixel
    let t = src - c;
    let w0 = t * (vec2<f32>(-0.5) + t * (vec2<f32>(1.0) - 0.5 * t));
    let w1 = vec2<f32>(1.0) + t * t * (vec2<f32>(-2.5) + 1.5 * t);
    let w2 = t * (vec2<f32>(0.5) + t * (vec2<f32>(2.0) - 1.5 * t));
    let w3 = t * t * (vec2<f32>(-0.5) + 0.5 * t);
    let wm = w1 + w2;
    let hi = vec2<f32>(f32(scale_u.src_w), f32(scale_u.src_h)) - vec2<f32>(0.5);
    let px = vec2<f32>(1.0) / vec2<f32>(textureDimensions(scale_src));
    let p0 = max(c - vec2<f32>(1.0), vec2<f32>(0.5)) * px;
    let pm = clamp(c + w2 / wm, vec2<f32>(0.5), hi) * px;
    let p3 = min(c + vec2<f32>(2.0), hi) * px;
    let mid = textureSampleLevel(scale_src, scale_smp, pm, 0.0).rgb;
    let n = textureSampleLevel(scale_src, scale_smp, vec2<f32>(pm.x, p0.y), 0.0).rgb;
    let s = textureSampleLevel(scale_src, scale_smp, vec2<f32>(pm.x, p3.y), 0.0).rgb;
    let w = textureSampleLevel(scale_src, scale_smp, vec2<f32>(p0.x, pm.y), 0.0).rgb;
    let e = textureSampleLevel(scale_src, scale_smp, vec2<f32>(p3.x, pm.y), 0.0).rgb;
    let km = wm.x * wm.y;
    let kn = wm.x * w0.y;
    let ks = wm.x * w3.y;
    let kw = w0.x * wm.y;
    let ke = w3.x * wm.y;
    let sum = (mid * km + n * kn + s * ks + w * kw + e * ke) / (km + kn + ks + kw + ke);
    // Against halos, as scale_bicubic does.
    let lo = min(mid, min(min(n, s), min(w, e))) - vec3<f32>(0.04);
    let up = max(mid, max(max(n, s), max(w, e))) + vec3<f32>(0.04);
    return vec4<f32>(clamp(clamp(sum, lo, up), vec3<f32>(0.0), vec3<f32>(1.0)), 1.0);
}

// ---- UI overlay (ADR 0004 R1, the GPU path): one straight-alpha RGBA image, exactly the
// target's own size, alpha-blended over the whole frame as a single full-screen quad - the GPU
// counterpart of app::draw_live_screen_rgba. Reuses scale_vs's own full-screen triangle; its own
// pipeline's group 3 holds only the texture (no uniform - a straight 1:1 pixel sample, never
// resampled, matching the CPU path's own exact-size gate, R3 still open).
@group(3) @binding(0) var ui_overlay_src: texture_2d<f32>;

// The blocks of the overlay that hold something (GpuLimits::tile_gpu), one instance each.
@vertex
fn ui_block_vs(@builtin(vertex_index) i: u32,
               @location(0) ndc: vec4<f32>) -> @builtin(position) vec4<f32> {
    return vec4<f32>(select(ndc.x, ndc.z, i == 1u || i >= 4u),
                     select(ndc.y, ndc.w, i == 2u || i == 3u || i == 5u), 0.0, 1.0);
}

@fragment
fn ui_overlay_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    return textureLoad(ui_overlay_src, vec2<i32>(i32(pos.x), i32(pos.y)), 0);
}

// Markers (GpuFrame::set_markers): small pictures and outlined boxes over the world, under the UI.
struct MarkerOut {
    @builtin(position) pos: vec4<f32>,
    @location(0) local: vec2<f32>,
    @location(1) @interpolate(flat) size: vec2<f32>,
    @location(2) @interpolate(flat) cell_y: i32,
    @location(3) @interpolate(flat) colour: vec4<f32>,
}

@vertex
fn marker_vs(
    @builtin(vertex_index) i: u32,
    @location(0) ndc: vec4<f32>,
    @location(1) size: vec2<f32>,
    @location(2) cell_y: i32,
    @location(3) colour: vec4<f32>,
) -> MarkerOut {
    var corner = array<vec2<f32>, 6>(
        vec2<f32>(0.0, 0.0), vec2<f32>(1.0, 0.0), vec2<f32>(0.0, 1.0),
        vec2<f32>(0.0, 1.0), vec2<f32>(1.0, 0.0), vec2<f32>(1.0, 1.0),
    );
    let c = corner[i];
    var out: MarkerOut;
    out.pos = vec4<f32>(mix(ndc.xy, ndc.zw, c), 0.0, 1.0);
    out.local = c * size;
    out.size = size;
    out.cell_y = cell_y;
    out.colour = colour;
    return out;
}

@fragment
fn marker_fs(in: MarkerOut) -> @location(0) vec4<f32> {
    if in.cell_y >= 0 {
        return textureLoad(ui_overlay_src, vec2<i32>(i32(in.local.x), i32(in.local.y) + in.cell_y), 0);
    }
    let edge = min(in.local, in.size - in.local);
    if min(edge.x, edge.y) > 1.0 {
        discard;
    }
    return in.colour;
}

// The UI overlay at its own size (e.g. 1920x1080 HUD in a 3840x2160 window) stretched onto
// [x0, x1) x [y0, y1) of the target: app::scale_ui_layer's premultiplied bilinear filter with
// clamped edges, outputting straight alpha for the same blend as ui_overlay_fs. Reuses group 3
// of scale_layout (uniform 0, texture 1).
struct UiScale {
    x0: f32,
    y0: f32,
    x1: f32,
    y1: f32,
    src_w: u32,
    src_h: u32,
    _pad0: u32,
    _pad1: u32,
};
@group(3) @binding(0) var<uniform> ui_scale_u: UiScale;

@fragment
fn ui_scaled_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    let u = ui_scale_u;
    if pos.x < u.x0 || pos.x >= u.x1 || pos.y < u.y0 || pos.y >= u.y1 {
        discard;
    }
    let size = vec2<f32>(f32(u.src_w), f32(u.src_h));
    // pos.xy is the pixel centre (c + 0.5), matching scale_ui_layer's taps.
    let s = (pos.xy - vec2<f32>(u.x0, u.y0)) * size / vec2<f32>(u.x1 - u.x0, u.y1 - u.y0) -
            vec2<f32>(0.5, 0.5);
    let fl = floor(s);
    let f = s - fl;
    let i = vec2<i32>(fl);
    let mx = vec2<i32>(i32(u.src_w) - 1, i32(u.src_h) - 1);
    let z = vec2<i32>(0, 0);
    let c00 = textureLoad(scale_src, clamp(i, z, mx), 0);
    let c01 = textureLoad(scale_src, clamp(i + vec2<i32>(1, 0), z, mx), 0);
    let c10 = textureLoad(scale_src, clamp(i + vec2<i32>(0, 1), z, mx), 0);
    let c11 = textureLoad(scale_src, clamp(i + vec2<i32>(1, 1), z, mx), 0);
    let a00 = c00.a * (1.0 - f.x) * (1.0 - f.y);
    let a01 = c01.a * f.x * (1.0 - f.y);
    let a10 = c10.a * (1.0 - f.x) * f.y;
    let a11 = c11.a * f.x * f.y;
    let a = a00 + a01 + a10 + a11;
    if a <= 0.0 {
        discard;
    }
    let rgb = (c00.rgb * a00 + c01.rgb * a01 + c10.rgb * a10 + c11.rgb * a11) / a;
    return vec4<f32>(rgb, a);
}

// Quarter-resolution (scale = 4) territory dim veil: R8Unorm mask where 0 = dimmed (~40% black)
// and 1 = lit (discarded). Reuses ui_overlay_src layout and scale_vs full-screen triangle.
@fragment
fn dim_veil_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    let dims = vec2<i32>(textureDimensions(ui_overlay_src));
    let max_c = max(dims - vec2<i32>(1, 1), vec2<i32>(0, 0));
    let mc = pos.xy * 0.25 - vec2<f32>(0.5, 0.5);
    let p0 = vec2<i32>(floor(mc));
    let f = mc - vec2<f32>(p0);
    let c00 = clamp(p0, vec2<i32>(0, 0), max_c);
    let c10 = clamp(p0 + vec2<i32>(1, 0), vec2<i32>(0, 0), max_c);
    let c01 = clamp(p0 + vec2<i32>(0, 1), vec2<i32>(0, 0), max_c);
    let c11 = clamp(p0 + vec2<i32>(1, 1), vec2<i32>(0, 0), max_c);
    let v00 = textureLoad(ui_overlay_src, c00, 0).r;
    let v10 = textureLoad(ui_overlay_src, c10, 0).r;
    let v01 = textureLoad(ui_overlay_src, c01, 0).r;
    let v11 = textureLoad(ui_overlay_src, c11, 0).r;
    let lit = mix(mix(v00, v10, f.x), mix(v01, v11, f.x), f.y);
    let alpha = (1.0 - lit) * (102.0 / 255.0);
    if alpha <= 0.001 {
        discard;
    }
    return vec4<f32>(0.0, 0.0, 0.0, alpha);
}

// Translucent cyan water diamond highlight for selected Shipyards: drawn right after sea_pipe
// and BEFORE objects_pipe & ships so tall foreground roofs/spires/cranes/masts occlude it with
// 100% pixel-exact Z-order, while terrain_view clips it strictly to sea-level water pixels.
struct WaterHlOut {
    @builtin(position) pos: vec4<f32>,
    @location(0) uv: vec2<f32>,
}

@vertex
fn water_highlight_vs(
    @builtin(vertex_index) vid: u32,
    @location(0) tile: vec2<f32>,
) -> WaterHlOut {
    var k = array<vec2<f32>, 6>(
        vec2<f32>(0.0, -1.0), vec2<f32>(1.0, 0.0), vec2<f32>(0.0, 1.0),
        vec2<f32>(0.0, -1.0), vec2<f32>(0.0, 1.0), vec2<f32>(-1.0, 0.0),
    );
    let u = k[vid];
    let hw = frame.tile_w * 0.5;
    let hh = frame.tile_h * 0.5;
    let cx = (tile.y - tile.x) * hw;
    let cy = (tile.x + tile.y + 1.0) * hh - frame.raise;
    var out: WaterHlOut;
    out.pos = to_clip(vec2<f32>(cx + u.x * hw, cy + u.y * hh));
    out.uv = u;
    return out;
}

@fragment
fn water_highlight_fs(in: WaterHlOut) -> @location(0) vec4<f32> {
    // Discard pixels where terrain rises above sea level (kSeaLevel=32, TERRAIN_SCALE=64 -> 2048).
    let th = textureLoad(terrain_view, vec2<i32>(i32(in.pos.x), i32(in.pos.y)), 0).r;
    if th != 0xFFFFu && th > 2112u {
        discard;
    }
    let d = abs(in.uv.x) + abs(in.uv.y);
    if d > 0.88 {
        return vec4<f32>(0.48, 0.95, 1.0, 0.66);
    }
    return vec4<f32>(0.26, 0.87, 1.0, 0.40);
}

// ---- Pixel-exact GPU Range Veil (Pass 2c) & Uniform Building Highlight (Pass 2d) ----
struct RangeU {
    dim_mode: u32,
    has_disc: u32,
    has_fp: u32,
    depth_on: u32,
    cx0: i32,
    cx1: i32,
    cy0: i32,
    cy1: i32,
    radius: u32,
    terr_w: u32,
    terr_h: u32,
    pad0: u32,
    fp_x0: i32,
    fp_y0: i32,
    fp_x1: i32,
    fp_y1: i32,
    d_ca: i32,
    d_cb: i32,
    d_sv: i32,
    d_base: i32,
    d_frac: i32,
    mid_y: i32,
    d_sz_corr: i32,
    door_count: u32,
    half: array<vec4<u32>, 17>,
    doors: array<vec4<i32>, 24>,
}
@group(3) @binding(3) var<uniform> range_u: RangeU;
@group(3) @binding(4) var range_terr_tex: texture_2d<u32>;
@group(2) @binding(7) var hl_atlas_z: texture_2d_array<u32>;

fn range_in_disc(t: vec2<i32>) -> bool {
    if range_u.has_disc == 0u {
        return false;
    }
    var dy: i32 = 0;
    if t.y < range_u.cy0 {
        dy = range_u.cy0 - t.y;
    } else if t.y > range_u.cy1 {
        dy = t.y - range_u.cy1;
    }
    let rad = min(range_u.radius, 64u);
    if dy > i32(rad) {
        return false;
    }
    let uy = u32(dy);
    let h = i32(range_u.half[uy >> 2u][uy & 3u]);
    return t.x >= range_u.cx0 - h && t.x <= range_u.cx1 + h;
}

fn range_is_lit(t: vec2<i32>) -> bool {
    if range_u.dim_mode == 0u {
        return true;
    }
    if range_u.dim_mode == 2u {
        return range_in_disc(t);
    }
    if t.x < 0 || t.y < 0 || u32(t.x) >= range_u.terr_w || u32(t.y) >= range_u.terr_h {
        return false;
    }
    return textureLoad(range_terr_tex, t, 0).r != 0u;
}

fn range_tile_from_th(th: u32, pos_xy: vec2<f32>) -> vec4<f32> {
    let z = select(max(f32(th) / 64.0, 32.0), 32.0, th == 0xFFFFu);
    let sp = vec2<f32>(frame.view_origin) + grid_pos(pos_xy);
    let p0 = vec2<f32>(sp.x, sp.y + z * frame.river_lambda);
    let ft = tile_pos(p0);
    let fl = floor(ft);
    return vec4<f32>(fl.x, fl.y, ft.x - fl.x, ft.y - fl.y);
}

fn range_tile_at(vp: vec2<i32>, pos_xy: vec2<f32>) -> vec4<f32> {
    return range_tile_from_th(textureLoad(terrain_view, vp, 0).r, pos_xy);
}

fn range_depth_at_f(vp_y: i32, h64: i32) -> f32 {
    let dy2 = 2 * (vp_y - range_u.mid_y) + 1;
    let num = f32(range_u.d_frac) + f32(range_u.d_ca) * f32(dy2) + f32(range_u.d_cb) * f32(h64);
    return f32(range_u.d_base) - floor(num / 256.0);
}

@fragment
fn range_veil_fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    let vp = vec2<i32>(floor(pos.xy));
    let th_here = textureLoad(terrain_view, vp, 0).r;
    let rt = range_tile_from_th(th_here, pos.xy);
    let ti = vec2<i32>(i32(rt.x), i32(rt.y));
    let tf = rt.zw;
    if frame.world_size.x > 0.0 && frame.world_size.y > 0.0 {
        if ti.x < 0 || ti.y < 0 || f32(ti.x) >= frame.world_size.x ||
           f32(ti.y) >= frame.world_size.y {
            discard;
        }
    }
    let edge_w = clamp(2.2 / max(frame.tile_h * 0.5, 4.0), 0.03, 0.22);
    let halo_w = edge_w * 0.65;
    // Clip ground-plane footprint, door-hint, and radius strokes cleanly behind upright 3D roofs
    // and lower building walls/fences (4 * 16 = 64 D256 units above terrain).
    let stroke_occluded = range_u.depth_on != 0u && textureLoad(obj_depth_view, vp, 0).r > 4u;
    let has_world = frame.world_size.x > 0.0 && frame.world_size.y > 0.0;
    let is_water_here = has_world && (th_here == 0xFFFFu || th_here <= 2048u);

    if !stroke_occluded && range_u.door_count > 0u {
        let dn = min(range_u.door_count, 24u);
        for (var di: u32 = 0u; di < dn; di = di + 1u) {
            let d = range_u.doors[di];
            if ti.x == d.x && ti.y == d.y {
                if d.z == 0 && is_water_here {
                    continue;
                }
                let on_edge = tf.x < edge_w || (1.0 - tf.x) < edge_w ||
                              tf.y < edge_w || (1.0 - tf.y) < edge_w;
                if on_edge {
                    if d.z == 1 {
                        return vec4<f32>(0.188, 0.941, 0.282, 0.95);
                    }
                    if d.z == 2 {
                        return vec4<f32>(0.980, 0.540, 0.140, 0.95);
                    }
                    return vec4<f32>(0.941, 0.753, 0.220, 0.95);
                }
            }
        }
    }

    if !stroke_occluded && range_u.has_fp != 0u && ti.x >= range_u.fp_x0 - 1 &&
       ti.x <= range_u.fp_x1 && ti.y >= range_u.fp_y0 - 1 && ti.y <= range_u.fp_y1 {
        let in_fp = ti.x >= range_u.fp_x0 && ti.x < range_u.fp_x1 &&
                    ti.y >= range_u.fp_y0 && ti.y < range_u.fp_y1;
        let fp_col = select(
            vec4<f32>(1.0, 0.933, 0.333, 0.95),
            select(vec4<f32>(0.910, 0.235, 0.188, 0.95),
                   vec4<f32>(0.985, 0.720, 0.120, 0.96), range_u.has_fp == 3u),
            range_u.has_fp >= 2u);
        if in_fp && ((tf.x < edge_w && ti.x == range_u.fp_x0) ||
                     (1.0 - tf.x < edge_w && ti.x + 1 == range_u.fp_x1) ||
                     (tf.y < edge_w && ti.y == range_u.fp_y0) ||
                     (1.0 - tf.y < edge_w && ti.y + 1 == range_u.fp_y1)) {
            return fp_col;
        }
        if in_fp && range_u.has_fp == 2u {
            let fw = max(f32(range_u.fp_x1 - range_u.fp_x0), 1.0);
            let fh = max(f32(range_u.fp_y1 - range_u.fp_y0), 1.0);
            let u = (f32(ti.x - range_u.fp_x0) + tf.x) / fw;
            let v = (f32(ti.y - range_u.fp_y0) + tf.y) / fh;
            let x_w = clamp(edge_w / min(fw, fh), 0.025, 0.14);
            if abs(u - v) < x_w || abs(u + v - 1.0) < x_w {
                return fp_col;
            }
        }
        if !in_fp && ((1.0 - tf.x < halo_w && ti.x + 1 == range_u.fp_x0 &&
                       ti.y >= range_u.fp_y0 && ti.y < range_u.fp_y1) ||
                      (tf.x < halo_w && ti.x == range_u.fp_x1 &&
                       ti.y >= range_u.fp_y0 && ti.y < range_u.fp_y1) ||
                      (1.0 - tf.y < halo_w && ti.y + 1 == range_u.fp_y0 &&
                       ti.x >= range_u.fp_x0 && ti.x < range_u.fp_x1) ||
                      (tf.y < halo_w && ti.y == range_u.fp_y1 &&
                       ti.x >= range_u.fp_x0 && ti.x < range_u.fp_x1)) {
            return vec4<f32>(0.094, 0.071, 0.031, 0.75);
        }
    }
    if range_u.has_disc != 0u {
        let rad_i = i32(min(range_u.radius, 64u)) + 1;
        let near_disc = ti.x >= range_u.cx0 - rad_i && ti.x <= range_u.cx1 + rad_i &&
                        ti.y >= range_u.cy0 - rad_i && ti.y <= range_u.cy1 + rad_i;
        if near_disc {
            let id = !is_water_here && range_in_disc(ti);
            if !stroke_occluded {
                // Screen-space 4-neighbor disc-membership contour stays 100% unbroken across
                // cliffs and stops cleanly at the island shoreline (never floating over open sea).
                let dims = vec2<i32>(textureDimensions(terrain_view));
                let vp_l = vec2<i32>(max(vp.x - 1, 0), vp.y);
                let vp_r = vec2<i32>(min(vp.x + 1, dims.x - 1), vp.y);
                let vp_u = vec2<i32>(vp.x, max(vp.y - 1, 0));
                let vp_d = vec2<i32>(vp.x, min(vp.y + 1, dims.y - 1));
                let th_l = textureLoad(terrain_view, vp_l, 0).r;
                let th_r = textureLoad(terrain_view, vp_r, 0).r;
                let th_u = textureLoad(terrain_view, vp_u, 0).r;
                let th_d = textureLoad(terrain_view, vp_d, 0).r;
                let in_l = !(has_world && (th_l == 0xFFFFu || th_l <= 2048u)) &&
                           range_in_disc(vec2<i32>(range_tile_from_th(th_l, vec2<f32>(f32(vp_l.x) + 0.5, f32(vp_l.y) + 0.5)).xy));
                let in_r = !(has_world && (th_r == 0xFFFFu || th_r <= 2048u)) &&
                           range_in_disc(vec2<i32>(range_tile_from_th(th_r, vec2<f32>(f32(vp_r.x) + 0.5, f32(vp_r.y) + 0.5)).xy));
                let in_u = !(has_world && (th_u == 0xFFFFu || th_u <= 2048u)) &&
                           range_in_disc(vec2<i32>(range_tile_from_th(th_u, vec2<f32>(f32(vp_u.x) + 0.5, f32(vp_u.y) + 0.5)).xy));
                let in_d = !(has_world && (th_d == 0xFFFFu || th_d <= 2048u)) &&
                           range_in_disc(vec2<i32>(range_tile_from_th(th_d, vec2<f32>(f32(vp_d.x) + 0.5, f32(vp_d.y) + 0.5)).xy));
                if id && (!in_l || !in_r || !in_u || !in_d) {
                    return vec4<f32>(0.659, 1.0, 1.0, 0.93);
                }
                if !id && !is_water_here && (in_l || in_r || in_u || in_d) {
                    return vec4<f32>(0.063, 0.188, 0.267, 0.82);
                }
            }
            if range_u.dim_mode == 2u {
                // FocusDisc (building influence radius): dim everything outside the disc
                // uniformly — including interior river tiles, beaches, surf, and ocean — so ONLY
                // the selected building's working radius stays lit (parity with CPU frame.cpp).
                if !range_in_disc(ti) {
                    // Keep upright tree canopies standing inside the focus disc un-bisected.
                    if stroke_occluded &&
                       (range_in_disc(ti + vec2<i32>(1, 1)) || range_in_disc(ti + vec2<i32>(2, 2))) {
                        discard;
                    }
                    return vec4<f32>(0.0, 0.0, 0.0, 102.0 / 255.0);
                }
                discard;
            }
        } else if range_u.dim_mode == 2u {
            return vec4<f32>(0.0, 0.0, 0.0, 102.0 / 255.0);
        }
    }
    if range_u.dim_mode != 0u {
        // Everything outside the territory is dimmed, beaches and sea as well. Overhanging tree
        // canopies standing inside lit territory are protected.
        if is_water_here && !stroke_occluded {
            // Nothing is built tile by tile on open sea: a soft rim instead of a zigzag.
            let q = vec2<f32>(ti) + tf - 0.5;
            let c = vec2<i32>(floor(q));
            let f = fract(q);
            let l = vec4<f32>(
                select(0.0, 1.0, range_is_lit(c)),
                select(0.0, 1.0, range_is_lit(c + vec2<i32>(1, 0))),
                select(0.0, 1.0, range_is_lit(c + vec2<i32>(0, 1))),
                select(0.0, 1.0, range_is_lit(c + vec2<i32>(1, 1))));
            let lit = mix(mix(l.x, l.y, f.x), mix(l.z, l.w, f.x), f.y);
            return vec4<f32>(0.0, 0.0, 0.0, (1.0 - lit) * 102.0 / 255.0);
        }
        if !range_is_lit(ti) {
            if stroke_occluded &&
               (range_is_lit(ti + vec2<i32>(1, 1)) || range_is_lit(ti + vec2<i32>(2, 2))) {
                discard;
            }
            return vec4<f32>(0.0, 0.0, 0.0, 102.0 / 255.0);
        }
    }
    discard;
}

struct BuildingHlOut {
    @builtin(position) pos: vec4<f32>,
    @location(0) local: vec2<f32>,
    @location(1) @interpolate(flat) src: vec2<u32>,
    @location(2) @interpolate(flat) size: vec2<u32>,
    @location(3) @interpolate(flat) layer_flags: vec2<u32>,
    @location(4) @interpolate(flat) depth_meta: vec4<i32>,
}

@vertex
fn building_hl_vs(
    @builtin(vertex_index) vid: u32,
    @location(0) pos: vec2<i32>,
    @location(1) size: vec2<u32>,
    @location(2) src: vec2<u32>,
    @location(3) layer_flags: vec2<u32>,
    @location(4) depth_meta: vec4<i32>,
) -> BuildingHlOut {
    let c = quad_corner(vid);
    let sz = vec2<f32>(size);
    let sp = vec2<f32>(pos) + c * sz;
    var out: BuildingHlOut;
    out.pos = to_clip(sp);
    out.local = c * sz;
    out.src = src;
    out.size = size;
    out.layer_flags = layer_flags;
    out.depth_meta = depth_meta;
    return out;
}

@fragment
fn building_hl_fs(in: BuildingHlOut) -> @location(0) vec4<f32> {
    let lx = i32(floor(in.local.x));
    let ly = i32(floor(in.local.y));
    let sw = i32(in.size.x);
    let sh = i32(in.size.y);
    if lx < 0 || ly < 0 || lx >= sw || ly >= sh {
        discard;
    }
    let layer = i32(in.layer_flags.x);
    let ac = vec2<i32>(in.src) + vec2<i32>(lx, ly);
    let texel = textureLoad(atlas, ac, layer, 0);
    if texel.a < 0.05 {
        discard;
    }
    let vp = vec2<i32>(floor(in.pos.xy));
    let flags = in.layer_flags.y;
    let cls = (flags >> 2u) & 3u;
    if range_u.depth_on != 0u && cls != 0u {
        let th = textureLoad(terrain_view, vp, 0).r;
        let front = textureLoad(obj_depth_view, vp, 0).r;
        let ref_h = select(i32(th), 0, th == 0xFFFFu);
        let gy = i32(floor(grid_pos(in.pos.xy).y));
        let scene_dz = range_depth_at_f(gy, ref_h) - f32(front) * 16.0;
        var pd = f32(in.depth_meta.x);
        if cls == 1u {
            let zb = textureLoad(hl_atlas_z, ac, layer, 0).r;
            pd = f32(in.depth_meta.x) + 256.0 * f32(bitcast<i32>(zb << 24u) >> 24u) +
                 f32((range_u.d_sz_corr * (ly - in.depth_meta.y)) >> 8u);
        } else if cls == 2u {
            pd = f32(in.depth_meta.x) + f32((range_u.d_sv * (ly - in.depth_meta.y)) >> 8u);
        } else {
            let draped = (flags & 64u) != 0u;
            let h64 = select(i32(64u * ((flags >> 8u) & 0xFFu)), i32(th), draped && th != 0xFFFFu);
            pd = range_depth_at_f(gy, h64);
        }
        if pd > scene_dz + 384.0 {
            discard;
        }
    }
    // OutOfRangeRim: dim protruding roof tips that overlap lit tiles without double-dimming.
    if in.depth_meta.z == 1 {
        let rt = range_tile_at(vp, in.pos.xy);
        let ti = vec2<i32>(i32(rt.x), i32(rt.y));
        if range_u.dim_mode == 0u || !range_is_lit(ti) {
            discard;
        }
        return vec4<f32>(0.0, 0.0, 0.0, (102.0 / 255.0) * texel.a);
    }
    // InRange: clear warm golden-ivory highlight for public service buildings serving a selected
    // house so Tavern/Chapel/Church/School/etc. stand out cleanly even in dense cities.
    let is_rim =
        (lx <= 0 || textureLoad(atlas, ac + vec2<i32>(-1, 0), layer, 0).a < 0.25) ||
        (lx + 1 >= sw || textureLoad(atlas, ac + vec2<i32>(1, 0), layer, 0).a < 0.25) ||
        (ly <= 0 || textureLoad(atlas, ac + vec2<i32>(0, -1), layer, 0).a < 0.25) ||
        (ly + 1 >= sh || textureLoad(atlas, ac + vec2<i32>(0, 1), layer, 0).a < 0.25);
    if is_rim {
        return vec4<f32>(mix(texel.rgb, vec3<f32>(1.0, 0.933, 0.520), 0.82), max(texel.a, 0.95));
    }
    return vec4<f32>(mix(texel.rgb, vec3<f32>(1.0, 0.961, 0.800), 0.24), texel.a);
}

// ---- Derived zoom levels: the 2x reduction of a chunk (chunk_reduce.hpp) ----
// One draw per source chunk, scissored to its quadrant of the destination
// chunk; the chunk bind group (group 1) is the source's. Integer arithmetic
// only, the same as the CPU reference reduce_chunks_2x (the planes' bytes are
// compared exactly in the tests).
struct ReduceU {
    origin: vec2<i32>,
    _pad: vec2<i32>,
    water: vec4<u32>,
}
@group(3) @binding(2) var<uniform> reduce_u: ReduceU;

struct ReduceOut {
    @location(0) ground: vec4<f32>,
    @location(1) objects: vec4<f32>,
    @location(2) field: vec4<u32>,
    @location(3) terrain: vec4<u32>,
    @location(4) obj_depth: vec4<u32>,
}

// round(sum / count) to nearest, ties up.
fn rmean(sum: u32, count: u32) -> u32 {
    return (2u * sum + count) / (2u * count);
}

fn byte_of(v: f32) -> u32 {
    return u32(floor(v * 255.0 + 0.5));
}

@fragment
fn reduce_fs(@builtin(position) pos: vec4<f32>) -> ReduceOut {
    let q = vec2<i32>(pos.xy) - reduce_u.origin;
    let has_ground = (chunk.flags & 1u) != 0u;
    let has_objects = (chunk.flags & 2u) != 0u;
    let has_field = (chunk.flags & 4u) != 0u;
    let has_terrain = (chunk.flags & 8u) != 0u;
    let has_obj_depth = (chunk.flags & 128u) != 0u;
    var lands = 0u;
    var gsum = vec3<u32>(0u);
    var tsum = 0u;
    var odmax = 0u;
    var a = 0u;
    var psum = vec3<u32>(0u);
    var cover = 0u;
    var shore = 0u;
    var depth = 0u;
    var bits = 0u;
    var slope = 0u;
    var water = 0u;
    for (var k = 0; k < 4; k = k + 1) {
        let t = q * 2 + vec2<i32>(k & 1, k >> 1);
        var land = has_ground;
        if has_terrain {
            let tv = textureLoad(terrain_chunk, t, 0).r;
            land = tv != 0xFFFFu;
            if land {
                tsum = tsum + tv;
            }
        }
        if land {
            lands = lands + 1u;
            if has_ground {
                let g = textureLoad(ground_tex, t, 0);
                gsum = gsum + vec3<u32>(byte_of(g.r), byte_of(g.g), byte_of(g.b));
            }
        }
        if has_objects {
            let o = textureLoad(objects_tex, t, 0);
            let pa = byte_of(o.a);
            a = a + pa;
            psum = psum + vec3<u32>(byte_of(o.r), byte_of(o.g), byte_of(o.b)) * pa;
        }
        if has_obj_depth {
            odmax = max(odmax, textureLoad(obj_depth_chunk, t, 0).r);
        }
        if has_field {
            let f = textureLoad(field_tex, t, 0);
            cover = cover + f.r;
            shore = shore + f.g;
            depth = depth + f.b;
            bits = bits | (f.a & 3u);
            if f.r > 0u {
                slope = slope + (f.a >> 2u);
                water = water + 1u;
            }
        }
    }
    var out: ReduceOut;
    var ground = vec3<u32>(reduce_u.water.x, reduce_u.water.y, reduce_u.water.z);
    if lands > 0u && has_ground {
        ground = vec3<u32>(rmean(gsum.x, lands), rmean(gsum.y, lands), rmean(gsum.z, lands));
    }
    out.ground = vec4<f32>(vec3<f32>(ground) / 255.0, 0.0);
    var obj = vec4<u32>(0u);
    if has_objects && a > 0u {
        obj = vec4<u32>(rmean(psum.x, a), rmean(psum.y, a), rmean(psum.z, a), rmean(a, 4u));
    }
    out.objects = vec4<f32>(obj) / 255.0;
    var field = vec4<u32>(255u, 255u, 255u, 1u);
    if has_field {
        var flags = bits;
        if water > 0u {
            flags = flags | (rmean(slope, water) << 2u);
        }
        field = vec4<u32>(rmean(cover, 4u), rmean(shore, 4u), rmean(depth, 4u), flags);
    }
    out.field = field;
    var terrain = 0xFFFFu;
    if lands > 0u && has_terrain {
        terrain = rmean(tsum, lands);
    }
    out.terrain = vec4<u32>(terrain, 0u, 0u, 0u);
    out.obj_depth = vec4<u32>(odmax, 0u, 0u, 0u);
    return out;
}

// ---- GPU-built chunks (T11 stage 2a): the exact
// binned compute pass for a chunk's objects and base planes. One invocation per
// chunk pixel walks the records of the pixel's bin in list order and repeats the
// CPU blitter bit for bit (iso.cpp over(), scene.cpp composite(), the per-island
// local canvas with its base reset). Integer `over` in u32 with floor division,
// so the result equals the CPU on every adapter (tolerance 0). The pass writes
// two storage buffers that the C++ side copies into the RGBA8 objects plane and
// the R8Uint base plane (those formats are not storage-writable in core WebGPU).
//
// The compute entry uses only group 0, at binding slots 10-19 (0-7 are the
// compositor's frame-wide bindings; the chunk-build pass never references them,
// so its pipeline layout is one bind group). Bindings mirror the C++ structs in
// gpu.cpp (ChunkBuild, the 32-byte ObjectRecord of chunk_draws.hpp, the 32-byte
// frame-table entry and the per-column keel of frame_table.hpp / residency.hpp).
struct ChunkBuild {
    // Scene pixel of the chunk's top-left corner (ChunkDraws::rect x, y).
    origin: vec2<i32>,
    // Chunk size in pixels (rect w, h); size.x must be a multiple of 4 (the base
    // plane packs four pixels per u32). kChunk = 512 satisfies it.
    size: vec2<u32>,
    bin_px: u32,
    bins_x: u32,
    // Canvas::base_band, and 1 when the base plane is tracked (bases).
    base_band: i32,
    bases: u32,
    // The depth (depth.hpp): 1 when the records carry it,
    // the group's constants ca, cb, sv, sh, depth::origin of the chunk's top row
    // (base, frac) and the sea plane in 1/64 HEIGHT units.
    depth_on: u32,
    d_ca: i32,
    d_cb: i32,
    d_sv: i32,
    d_sh: i32,
    d_base: i32,
    d_frac: i32,
    sea_h64: i32,
    lift_q8: i32,
    d_sz_corr: i32,
    _pad1: u32,
    _pad2: u32,
}
// Bytes per ObjectRecord / frame-table entry, as u32 counts.
const CB_RECORD_U32: u32 = 8u;  // kObjectRecordBytes / 4
const CB_FRAME_U32: u32 = 8u;   // frame-table entry: layer, ax, ay, w, h, anchor_y, keel_off, resident
const CB_CLIP_NONE: u32 = 0xFFFFFFFFu;
const CB_SHADOW: u32 = 1u;      // object_flags::kShadow
const CB_TRACK_BASE: u32 = 2u;  // object_flags::kTrackBase
// object_flags::kDepthClass* / kDepthWrite / kDepthSkipHalf / kDrapedRoad / kCoastSlack; depth::kNone.
const CB_DEPTH_CLASS_SHIFT: u32 = 2u;
const CB_DEPTH_WRITE: u32 = 16u;
const CB_DEPTH_SKIP_HALF: u32 = 32u;
const CB_DRAPED_ROAD: u32 = 64u;
const CB_NO_FIG_OCCLUDE: u32 = 128u;
const CB_COAST_SLACK: u32 = 65536u;
const CB_DEPTH_ONLY: u32 = 131072u;
const CB_DEPTH_NONE: i32 = 2147483647;
const CB_NO_TERRAIN: u32 = 0xFFFFu;
const CB_FLAT_SLACK64: i32 = 3072; // depth::kFlatSlack64 (48 HEIGHT units)

@group(0) @binding(10) var<uniform> cb: ChunkBuild;
@group(0) @binding(11) var<storage, read> cb_records: array<u32>;
@group(0) @binding(12) var<storage, read> cb_bin_off: array<u32>;
@group(0) @binding(13) var<storage, read> cb_bin_idx: array<u32>;
@group(0) @binding(14) var<storage, read> cb_clips: array<i32>;
@group(0) @binding(15) var<storage, read> cb_frames: array<u32>;
@group(0) @binding(16) var<storage, read> cb_keel: array<u32>;
@group(0) @binding(17) var<storage, read_write> cb_objects: array<u32>;
@group(0) @binding(18) var<storage, read_write> cb_base: array<atomic<u32>>;
@group(0) @binding(19) var cb_atlas: texture_2d_array<f32>;
// The frames' z bytes at the atlas places; the chunk's terrain plane (u16, two per
// u32); the submerged plane out (one byte per pixel, as cb_base).
@group(0) @binding(20) var cb_atlas_z: texture_2d_array<u32>;
@group(0) @binding(21) var<storage, read> cb_terrain: array<u32>;
@group(0) @binding(22) var<storage, read_write> cb_sub: array<atomic<u32>>;
@group(0) @binding(23) var<storage, read_write> cb_obj_depth: array<atomic<u32>>;

// depth::at at chunk-local twice-row y2 and height h64, from the chunk's origin
// (depth::origin): base - floor((frac + ca * y2 + cb * h64) / 256). WGSL's >> on
// i32 is arithmetic, i.e. floor division by 256, as div_euclid on the CPU.
fn cb_depth_at(y2: i32, h64: i32) -> i32 {
    return cb.d_base - ((cb.d_frac + cb.d_ca * y2 + cb.d_cb * h64) >> 8u);
}

// Read one packed u16 terrain sample from cb_terrain at chunk pixel (px, py).
fn cb_terrain_at(px: i32, py: i32) -> u32 {
    if px < 0 || py < 0 || u32(px) >= cb.size.x || u32(py) >= cb.size.y {
        return CB_NO_TERRAIN;
    }
    let idx = u32(py) * cb.size.x + u32(px);
    return (cb_terrain[idx / 2u] >> ((idx & 1u) * 16u)) & 0xFFFFu;
}

// depth::drape_shade_q8 mirror: zoom-invariant directional slope shading [196..276].
fn cb_drape_shade_q8(px: i32, py: i32, th: u32) -> u32 {
    if th == CB_NO_TERRAIN || cb.lift_q8 <= 0 {
        return 256u;
    }
    let tl = cb_terrain_at(px - 1, py);
    let tr = cb_terrain_at(px + 1, py);
    let tu = cb_terrain_at(px, py - 1);
    let td = cb_terrain_at(px, py + 1);
    let hl = tl != CB_NO_TERRAIN;
    let hr = tr != CB_NO_TERRAIN;
    let hu = tu != CB_NO_TERRAIN;
    let hd = td != CB_NO_TERRAIN;
    let ti = i32(th);
    let gx = select(select(select(0, 2 * (ti - i32(tl)), hl), 2 * (i32(tr) - ti), hr),
                    i32(tr) - i32(tl), hl && hr);
    let gy = select(select(select(0, 2 * (ti - i32(tu)), hu), 2 * (i32(td) - ti), hd),
                    i32(td) - i32(tu), hu && hd);
    let sx_q4 = (clamp(gx, -16384, 16384) * cb.lift_q8) >> 10u;
    let sy_q4 = (clamp(gy, -16384, 16384) * cb.lift_q8) >> 10u;
    let delta = clamp((-(sx_q4 + 2 * sy_q4)) >> 1u, -60, 20);
    return u32(256 + delta);
}

// dst = src over dst, straight-alpha 8-bit integers in units of 1/255², floor
// division: iso.cpp over() repeated exactly. Components are 0..255 in a vec4<u32>.
fn cb_over(dst: vec4<u32>, src: vec4<u32>) -> vec4<u32> {
    let a = src.w;
    if a == 0u {
        return dst;
    }
    if a == 255u {
        return src;
    }
    let da = dst.w;
    let out_a = a * 255u + da * (255u - a);
    var o: vec4<u32>;
    // The largest numerator is 255*255*255 + 255*255*255 < 2^32.
    o.x = (src.x * a * 255u + dst.x * da * (255u - a)) / out_a;
    o.y = (src.y * a * 255u + dst.y * da * (255u - a)) / out_a;
    o.z = (src.z * a * 255u + dst.z * da * (255u - a)) / out_a;
    o.w = out_a / 255u;
    return o;
}

@compute @workgroup_size(8, 8)
fn chunk_build_cs(@builtin(global_invocation_id) gid: vec3<u32>) {
    let x = gid.x;
    let y = gid.y;
    if x >= cb.size.x || y >= cb.size.y {
        return;
    }
    let sx = cb.origin.x + i32(x);
    let sy = cb.origin.y + i32(y);
    let bin = (y / cb.bin_px) * cb.bins_x + (x / cb.bin_px);

    // The chunk canvas pixel (acc / abase) and the current island's local canvas
    // pixel (loc / lbase), composited when the segment ends (replay_binned).
    var acc = vec4<u32>(0u, 0u, 0u, 0u);
    var loc = vec4<u32>(0u, 0u, 0u, 0u);
    var abase = 255u;
    var lbase = 255u;
    var has_seg = false;
    var seg = 0u;

    // depth::Target::from_terrain: the terrain's depth at the pixel centre.
    let ti = y * cb.size.x + x;
    let th = (cb_terrain[ti / 2u] >> ((ti & 1u) * 16u)) & 0xFFFFu;
    var dz = CB_DEPTH_NONE;
    if th != CB_NO_TERRAIN {
        dz = cb_depth_at(2 * i32(y) + 1, i32(th));
    }
    var dz_obj = false; // depth::Target::written bit 0
    var fig_occ = false; // depth::Target::written bit 1 (upright object occludes land figures)
    var fig_dz = CB_DEPTH_NONE; // upright building/roof depth for dynamic figure occlusion
    var tested = false;

    let start = cb_bin_off[bin];
    let end = cb_bin_off[bin + 1u];
    for (var k = start; k < end; k = k + 1u) {
        let rec = cb_bin_idx[k] * CB_RECORD_U32;
        let rx = bitcast<i32>(cb_records[rec + 0u]);
        let ry = bitcast<i32>(cb_records[rec + 1u]);
        let frame = cb_records[rec + 2u];
        let flags = cb_records[rec + 3u];
        let clip = cb_records[rec + 4u];

        var into_loc = false;
        if clip == CB_CLIP_NONE {
            // Close the open segment onto the chunk canvas (composite()).
            if has_seg {
                acc = cb_over(acc, loc);
                if loc.w != 0u {
                    abase = lbase;
                }
                loc = vec4<u32>(0u, 0u, 0u, 0u);
                lbase = 255u;
                has_seg = false;
            }
        } else {
            if !has_seg || seg != clip {
                if has_seg {
                    acc = cb_over(acc, loc);
                    if loc.w != 0u {
                        abase = lbase;
                    }
                    loc = vec4<u32>(0u, 0u, 0u, 0u);
                    lbase = 255u;
                }
                has_seg = true;
                seg = clip;
            }
            into_loc = true;
            // The local canvas is blank(clip): a pixel outside the clip rect is
            // not drawn into it.
            let c = clip * 4u;
            let x0 = cb_clips[c + 0u];
            let y0 = cb_clips[c + 1u];
            let x1 = cb_clips[c + 2u];
            let y1 = cb_clips[c + 3u];
            if sx < x0 || sy < y0 || sx >= x1 || sy >= y1 {
                continue;
            }
        }

        let fb = frame * CB_FRAME_U32;
        if cb_frames[fb + 7u] == 0u {
            continue; // not resident (never expected: the pass waits for frames)
        }
        let layer = cb_frames[fb + 0u];
        let ax = bitcast<i32>(cb_frames[fb + 1u]);
        let ay = bitcast<i32>(cb_frames[fb + 2u]);
        let fw = bitcast<i32>(cb_frames[fb + 3u]);
        let fh = bitcast<i32>(cb_frames[fb + 4u]);
        let anchor_y = bitcast<i32>(cb_frames[fb + 5u]);
        let keel_off = cb_frames[fb + 6u];
        let draped = (flags & CB_DRAPED_ROAD) != 0u && cb.depth_on != 0u && cb.lift_q8 > 0;
        let lx = sx - rx;
        var ly = sy - ry;
        var t = vec4<u32>(0u, 0u, 0u, 0u);
        if draped {
            let pad = ((2304 * cb.lift_q8 + 8192) >> 14u) + 2;
            if lx < 0 || lx >= fw || sy < ry - pad || sy >= ry + fh + pad {
                continue;
            }
            var ly0 = ly;
            var frac = 0u;
            if th != CB_NO_TERRAIN {
                let h_ref64 = i32(64u * ((flags >> 8u) & 0xFFu));
                let raw_dh64 = i32(th) - h_ref64;
                if abs(raw_dh64) > 2304 {
                    continue;
                }
                let dh64 = clamp(raw_dh64, -2304, 2304);
                let q14 = dh64 * cb.lift_q8;
                ly0 = ly0 + (q14 >> 14u);
                frac = u32((q14 >> 10u) & 15);
            }
            var t0 = vec4<u32>(0u, 0u, 0u, 0u);
            if ly0 >= 0 && ly0 < fh {
                let f0 = textureLoad(cb_atlas, vec2<i32>(ax + lx, ay + ly0), layer, 0);
                t0 = vec4<u32>(u32(round(f0.x * 255.0)), u32(round(f0.y * 255.0)),
                               u32(round(f0.z * 255.0)), u32(round(f0.w * 255.0)));
            }
            var t1 = vec4<u32>(0u, 0u, 0u, 0u);
            if frac != 0u && ly0 + 1 >= 0 && ly0 + 1 < fh {
                let f1 = textureLoad(cb_atlas, vec2<i32>(ax + lx, ay + ly0 + 1), layer, 0);
                t1 = vec4<u32>(u32(round(f1.x * 255.0)), u32(round(f1.y * 255.0)),
                               u32(round(f1.z * 255.0)), u32(round(f1.w * 255.0)));
            }
            if frac == 0u {
                t = t0;
                ly = ly0;
            } else if t0.w != 0u && t1.w != 0u {
                let w1 = frac;
                let w0 = 16u - frac;
                t = (t0 * w0 + t1 * w1 + vec4<u32>(8u)) >> vec4<u32>(4u);
                ly = select(ly0, ly0 + 1, frac >= 8u);
            } else {
                t = select(t0, t1, frac >= 8u);
                ly = select(ly0, ly0 + 1, frac >= 8u);
            }
            if t.w == 0u {
                continue;
            }
        } else {
            if lx < 0 || ly < 0 || lx >= fw || ly >= fh {
                continue;
            }
            let texel = textureLoad(cb_atlas, vec2<i32>(ax + lx, ay + ly), layer, 0);
            t = vec4<u32>(u32(round(texel.x * 255.0)), u32(round(texel.y * 255.0)),
                          u32(round(texel.z * 255.0)), u32(round(texel.w * 255.0)));
            if t.w == 0u {
                continue;
            }
        }
        let shadow = (flags & CB_SHADOW) != 0u;
        // depth::test / depth::untest (chunk_draws.cpp replay with a target).
        let cls = (flags >> CB_DEPTH_CLASS_SHIFT) & 3u;
        if !shadow && cb.depth_on != 0u {
            if cls == 0u {
                tested = false;
            } else {
                let base = bitcast<i32>(cb_records[rec + 6u]);
                var pd = base;
                if cls == 1u {
                    let zb = textureLoad(cb_atlas_z, vec2<i32>(ax + lx, ay + ly), layer, 0).r;
                    pd = base + 256 * (bitcast<i32>(zb << 24u) >> 24u) +
                         ((cb.d_sz_corr * (ly - anchor_y)) >> 8u);
                } else if cls == 2u {
                    // The upright ramp from the frame's anchor row (depth::pixel). i32: equal to the CPU's
                    // i64 product up to 32 324 rows from the anchor at group 2 (depth.md 2.4, limit).
                    pd = base + ((cb.d_sv * (ly - anchor_y)) >> 8u);
                } else {
                    // The flat plane through the anchor at the pixel centre (depth::pixel),
                    // lifted by depth::kFlatSlack64 over bare terrain (depth::test); terrain-draped
                    // roads evaluate depth at `th` so elevated hills pass and foreground upright 3D
                    // objects still occlude accurately.
                    if draped && th != CB_NO_TERRAIN {
                        pd = cb_depth_at(2 * i32(y) + 1,
                                         i32(th) + select(CB_FLAT_SLACK64, 0, dz_obj));
                    } else {
                        pd = cb_depth_at(2 * i32(y) + 1, i32(64u * ((flags >> 8u) & 0xFFu)) +
                                                             select(CB_FLAT_SLACK64, 0, dz_obj));
                    }
                }
                // Match CPU depth::test (AnnoDisplay.dll whole-u16 compare for Class::Z, nearest-u16
                // + coast_slack against bare terrain).
                var cmp_dz = dz;
                if (flags & CB_COAST_SLACK) != 0u && !dz_obj && th != CB_NO_TERRAIN {
                    let h64 = i32(64u * ((flags >> 8u) & 0xFFu));
                    if i32(th) > h64 &&
                       (i32(th) < h64 + 1024 || (i32(th) <= 3072 && i32(th) <= h64 + 1024)) {
                        cmp_dz = cb_depth_at(2 * i32(y) + 1, h64);
                    }
                }
                let behind = select(pd > cmp_dz, (pd >> 8u) > (cmp_dz >> 8u), cls == 1u);
                if behind {
                    continue;
                }
                let half = (flags & CB_DEPTH_SKIP_HALF) != 0u && t.w == 128u;
                let depth_only = (flags & CB_DEPTH_ONLY) != 0u;
                if depth_only {
                    // Single-set animated building bodies write solid wall/roof depth into
                    // fig_dz only (leaving level-1 smoke puffs and static dz/RGB untouched).
                    if (flags & CB_DEPTH_WRITE) != 0u && !half && (flags & CB_NO_FIG_OCCLUDE) == 0u {
                        fig_dz = min(fig_dz, pd);
                    }
                    continue;
                }
                if (flags & CB_DEPTH_WRITE) != 0u {
                    if (flags & CB_NO_FIG_OCCLUDE) == 0u {
                        // Static BSH_RGBAZ roofs may carry level-1 edge/thatch pixels; still record
                        // fig_dz so villagers walking behind a roof never show through pinholes.
                        fig_dz = min(fig_dz, pd);
                    } else if !half && pd <= fig_dz {
                        fig_dz = CB_DEPTH_NONE;
                    }
                }
                if (flags & CB_DEPTH_WRITE) != 0u && !half {
                    dz = pd;
                    dz_obj = true;
                    fig_occ = (flags & CB_NO_FIG_OCCLUDE) == 0u;
                }
                tested = true;
            }
        }
        if (flags & CB_DEPTH_ONLY) != 0u {
            continue;
        }
        var color = t;
        if draped && !shadow && th != CB_NO_TERRAIN {
            let sq8 = cb_drape_shade_q8(i32(x), i32(y), th);
            if sq8 != 256u {
                color = vec4<u32>(min((color.x * sq8 + 128u) >> 8u, 255u),
                                  min((color.y * sq8 + 128u) >> 8u, 255u),
                                  min((color.z * sq8 + 128u) >> 8u, 255u),
                                  color.w);
            }
        }
        if shadow {
            color = vec4<u32>(0u, 0u, 0u, 96u); // iso::kShadow
        }
        if into_loc {
            loc = cb_over(loc, color);
        } else {
            acc = cb_over(acc, color);
        }
        if (flags & CB_TRACK_BASE) != 0u {
            let keel = bitcast<i32>(cb_keel[keel_off + u32(lx)]);
            var b = 255u;
            if keel + cb.base_band >= anchor_y {
                b = u32(min(keel - ly, 254));
            }
            if into_loc {
                lbase = b;
            } else {
                abase = b;
            }
        }
    }
    if has_seg {
        acc = cb_over(acc, loc);
        if loc.w != 0u {
            abase = lbase;
        }
    }

    // objects: RGBA8 bytes little-endian (r | g<<8 | b<<16 | a<<24), one u32 per
    // pixel; copied into the RGBA8Unorm objects plane.
    let oi = y * cb.size.x + x;
    cb_objects[oi] = acc.x | (acc.y << 8u) | (acc.z << 16u) | (acc.w << 24u);

    // base: one byte per pixel, four pixels per u32 (the row stride size.x is a
    // multiple of 4). cb_base is cleared to 0 before the dispatch, so each lane
    // OR-ing its own byte is race-free and order-independent.
    if cb.bases != 0u {
        let idx = (y * cb.size.x + x) / 4u;
        let lane = (x & 3u) * 8u;
        atomicOr(&cb_base[idx], abase << lane);
    }

    // depth::Target::submerged: the last object pixel was tested and the scene's
    // depth lies behind the sea plane. cb_sub is cleared before the dispatch.
    if cb.depth_on != 0u && tested && cb_depth_at(2 * i32(y) + 1, cb.sea_h64) <= dz {
        let idx = (y * cb.size.x + x) / 4u;
        let lane = (x & 3u) * 8u;
        atomicOr(&cb_sub[idx], 1u << lane);
    }

    // depth::Target::obj_depth: upright 3D static object front offset (1/16 depth units, u16,
    // two pixels per u32). cb_obj_depth is cleared before the dispatch.
    let eff_fig_dz = select(fig_dz, min(dz, fig_dz), dz != CB_DEPTH_NONE && fig_occ);
    if cb.depth_on != 0u && eff_fig_dz != CB_DEPTH_NONE {
        let ref_h = select(i32(th), 0, th == CB_NO_TERRAIN);
        let ref_dz = cb_depth_at(2 * i32(y) + 1, ref_h);
        if eff_fig_dz < ref_dz {
            let front = min(u32((ref_dz - eff_fig_dz + 8) >> 4u), 65535u);
            if front != 0u {
                let idx = (y * cb.size.x + x) / 2u;
                let lane = (x & 1u) * 16u;
                atomicOr(&cb_obj_depth[idx], front << lane);
            }
        }
    }
}

// ---- GPU ground (ChunkBuilder::GpuGround, ground_list.hpp) ------------------------------
// The ground, terrain and sea field planes of a chunk from its ground tile list: a port of
// draw_ground_grids (iso.cpp) per tile, Scene::terrain_plane and sea::field_at_with without
// the river branch (the CPU builds every chunk a river can reach). Same f32 operations in the
// same order as the CPU; a fused multiply-add may still move a value by one unit
// (ground_gpu_test counts those).

struct GroundBuild {
    rect_x: i32,
    rect_y: i32,
    rect_w: u32,
    rect_h: u32,
    tw: f32,
    th: f32,
    ppu: f32,
    // Open water as 0RGB (GroundTextures::water).
    water: u32,
    n_recs: u32,
    flip_diag: u32,
    _p1: u32,
    _p2: u32,
}
@group(0) @binding(30) var<uniform> gb: GroundBuild;
// Per segment 9 words: island, off_x, off_y, clip x, y, w, h, first, count (GroundSegment).
@group(0) @binding(31) var<storage, read> gb_segs: array<u32>;
// Per record 2 words: tile index, segment.
@group(0) @binding(32) var<storage, read> gb_recs: array<u32>;
// Per island 12 words (GROUND_DIR_*).
@group(0) @binding(33) var<storage, read> gb_dir: array<u32>;
@group(0) @binding(34) var<storage, read> gb_idata: array<u32>;
// 256 words texture id -> layer + 1 (0 = not in Felder.tex), then 256 x 256 0RGB per layer.
@group(0) @binding(35) var<storage, read> gb_tex: array<u32>;
@group(0) @binding(36) var<storage, read_write> gb_win: array<atomic<u32>>;
@group(0) @binding(37) var<storage, read_write> gb_ground: array<u32>;
@group(0) @binding(38) var<storage, read_write> gb_field: array<u32>;
@group(0) @binding(39) var<storage, read_write> gb_terrain: array<u32>;

const GROUND_DIR_W: u32 = 0u;
const GROUND_DIR_H: u32 = 1u;
// Per tile: gfx | height << 16 | water height << 24.
const GROUND_DIR_TILES: u32 = 2u;
// Per corner f32 bits: IslandWater::open, IslandWater::shore.
const GROUND_DIR_OPEN: u32 = 3u;
const GROUND_DIR_SHORE: u32 = 4u;
// Bit sets: IslandWater::sea_chunk (per 8 x 8 block), IslandWater::empty_cell (per tile).
const GROUND_DIR_SEA: u32 = 5u;
const GROUND_DIR_EMPTY: u32 = 6u;
const GROUND_DIR_SHORE_H: u32 = 7u;
// Bit 0: the island has an IslandWater; bit 1: its cells are classified.
const GROUND_DIR_FLAGS: u32 = 8u;
const GROUND_DIR_WORDS: u32 = 12u;
// sea::FieldTexel for no island: cover, shore, depth 255, flags 1.
const GROUND_FIELD_NONE: u32 = 0x01FFFFFFu;

struct GroundIsland {
    base: u32,
    w: u32,
    h: u32,
}

fn gi_of(island: u32) -> GroundIsland {
    let b = island * GROUND_DIR_WORDS;
    return GroundIsland(b, gb_dir[b + GROUND_DIR_W], gb_dir[b + GROUND_DIR_H]);
}

fn gi_tile(gi: GroundIsland, x: u32, y: u32) -> u32 {
    let cx = min(x, gi.w - 1u);
    let cy = min(y, gi.h - 1u);
    return gb_idata[gb_dir[gi.base + GROUND_DIR_TILES] + cy * gi.w + cx];
}

fn gi_height(gi: GroundIsland, x: u32, y: u32) -> f32 {
    return f32((gi_tile(gi, x, y) >> 16u) & 0xFFu);
}

fn gi_wheight(gi: GroundIsland, x: u32, y: u32) -> f32 {
    return f32(gi_tile(gi, x, y) >> 24u);
}

fn gi_bit(gi: GroundIsland, which: u32, i: u32) -> bool {
    return ((gb_idata[gb_dir[gi.base + which] + i / 32u] >> (i % 32u)) & 1u) != 0u;
}

fn gi_float(gi: GroundIsland, which: u32, x: u32, y: u32) -> f32 {
    let cx = min(x, gi.w - 1u);
    let cy = min(y, gi.h - 1u);
    return bitcast<f32>(gb_idata[gb_dir[gi.base + which] + cy * gi.w + cx]);
}

// raster_triangle's edge function.
fn g_edge(p: vec2<f32>, q: vec2<f32>, r: vec2<f32>) -> f32 {
    return (q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x);
}

// tile_screen at corner (cx, cy), raised by `h` HEIGHT units (draw_ground_grids' screen).
fn g_corner(cx: f32, cy: f32, h: f32) -> vec2<f32> {
    let sx = (cy - cx) * gb.tw / 2.0;
    let sy = (cx + cy) * gb.th / 2.0;
    return vec2<f32>(sx, sy - h * gb.ppu);
}

struct GroundTri {
    v0: vec2<f32>,
    v1: vec2<f32>,
    v2: vec2<f32>,
    uv0: vec2<f32>,
    uv1: vec2<f32>,
    uv2: vec2<f32>,
}

// Triangle `tri` (0: A, B, C; 1: C, B, D, split along B-C as the original) of tile `tile`.
fn g_tri(gi: GroundIsland, tile: u32, tri: u32) -> GroundTri {
    let x = tile % gi.w;
    let y = tile / gi.w;
    let fx = f32(x);
    let fy = f32(y);
    let a = g_corner(fx, fy, gi_height(gi, x, y));
    let c = g_corner(fx + 1.0, fy, gi_height(gi, x + 1u, y));
    let b = g_corner(fx, fy + 1.0, gi_height(gi, x, y + 1u));
    let d = g_corner(fx + 1.0, fy + 1.0, gi_height(gi, x + 1u, y + 1u));
    if gb.flip_diag != 0u {
        if tri == 0u {
            return GroundTri(a, b, d, vec2<f32>(0.0, 0.0), vec2<f32>(0.0, 1.0), vec2<f32>(1.0, 1.0));
        }
        return GroundTri(a, d, c, vec2<f32>(0.0, 0.0), vec2<f32>(1.0, 1.0), vec2<f32>(1.0, 0.0));
    }
    if tri == 0u {
        return GroundTri(a, b, c, vec2<f32>(0.0, 0.0), vec2<f32>(0.0, 1.0), vec2<f32>(1.0, 0.0));
    }
    return GroundTri(c, b, d, vec2<f32>(1.0, 0.0), vec2<f32>(0.0, 1.0), vec2<f32>(1.0, 1.0));
}

// Pass A: one thread per (record, triangle); every pixel centre a triangle covers keeps the
// highest draw index (record * 2 + triangle + 1): the last drawn, as the CPU overwrites.
@compute @workgroup_size(64)
fn ground_raster_cs(@builtin(global_invocation_id) gid: vec3<u32>) {
    let k = gid.x;
    if k >= gb.n_recs * 2u {
        return;
    }
    let rec = k / 2u;
    let tri = k % 2u;
    let tile = gb_recs[rec * 2u];
    let seg = gb_recs[rec * 2u + 1u] * 9u;
    let gi = gi_of(gb_segs[seg]);
    if gi.w == 0u || gi.h == 0u || tile >= gi.w * gi.h {
        return;
    }
    let off = vec2<i32>(bitcast<i32>(gb_segs[seg + 1u]), bitcast<i32>(gb_segs[seg + 2u]));
    // The island's canvas: the segment clip in island-local pixels.
    let cx0 = bitcast<i32>(gb_segs[seg + 3u]) - off.x;
    let cy0 = bitcast<i32>(gb_segs[seg + 4u]) - off.y;
    let cx1 = cx0 + bitcast<i32>(gb_segs[seg + 5u]) - 1;
    let cy1 = cy0 + bitcast<i32>(gb_segs[seg + 6u]) - 1;
    let t = g_tri(gi, tile, tri);
    let area = g_edge(t.v0, t.v1, t.v2);
    if abs(area) < 1e-6 {
        return;
    }
    let x0 = max(i32(floor(min(min(t.v0.x, t.v1.x), t.v2.x))), cx0);
    let x1 = min(i32(ceil(max(max(t.v0.x, t.v1.x), t.v2.x))), cx1);
    let y0 = max(i32(floor(min(min(t.v0.y, t.v1.y), t.v2.y))), cy0);
    let y1 = min(i32(ceil(max(max(t.v0.y, t.v1.y), t.v2.y))), cy1);
    let sgn = select(-1.0, 1.0, area >= 0.0);
    let eps = -1e-3 * abs(area);
    let code = k + 1u;
    for (var py = y0; py <= y1; py = py + 1) {
        for (var px = x0; px <= x1; px = px + 1) {
            let p = vec2<f32>(f32(px) + 0.5, f32(py) + 0.5);
            let w0 = g_edge(t.v1, t.v2, p) * sgn;
            let w1 = g_edge(t.v2, t.v0, p) * sgn;
            let w2 = g_edge(t.v0, t.v1, p) * sgn;
            if w0 < eps || w1 < eps || w2 < eps {
                continue;
            }
            let sx = u32(px + off.x - gb.rect_x);
            let sy = u32(py + off.y - gb.rect_y);
            atomicMax(&gb_win[sy * gb.rect_w + sx], code);
        }
    }
}

// roundf for v >= 0 (half away from zero).
fn g_round(v: f32) -> f32 {
    return floor(v + 0.5);
}

// sat_cast<std::uint8_t>(clampf(v, 0, 255)): NaN gives 0.
fn g_byte(v: f32) -> u32 {
    if (bitcast<u32>(v) & 0x7FFFFFFFu) > 0x7F800000u {
        return 0u;
    }
    return u32(clamp(v, 0.0, 255.0));
}

fn g_lerp(a: f32, b: f32, t: f32) -> f32 {
    return a + (b - a) * t;
}

// noise3_at (iso.cpp) at the integer z `iz`.
fn g_noise3_at(x: f32, y: f32, iz: i32) -> f32 {
    let fx = floor(x);
    let fy = floor(y);
    let ix = i32(fx);
    let iy = i32(fy);
    let tx = x - fx;
    let ty = y - fy;
    let u = tx * tx * (3.0 - 2.0 * tx);
    let v = ty * ty * (3.0 - 2.0 * ty);
    return g_lerp(g_lerp(hash3(ix, iy, iz), hash3(ix + 1, iy, iz), u),
                  g_lerp(hash3(ix, iy + 1, iz), hash3(ix + 1, iy + 1, iz), u), v);
}

// height_noise (sea.cpp): shore_noise 2, weights 2 and 0.6.
fn g_height_noise(x: f32, y: f32) -> f32 {
    let amp = 2.0;
    return (g_noise3_at(x * 0.9, y * 0.9, 11) - 0.5) * 2.0 * amp +
        (g_noise3_at(x * 2.7, y * 2.7, 23) - 0.5) * 0.6 * amp;
}

fn g_bspline(t: f32) -> vec4<f32> {
    let t2 = t * t;
    let t3 = t2 * t;
    let u = 1.0 - t;
    return vec4<f32>(u * u * u / 6.0, (3.0 * t3 - 6.0 * t2 + 4.0) / 6.0,
                     (-3.0 * t3 + 3.0 * t2 + 3.0 * t + 1.0) / 6.0, t3 / 6.0);
}

// sea::smooth_height over the water's heights (IslandWater::heights).
fn g_smooth(gi: GroundIsland, x: f32, y: f32) -> f32 {
    let fx = floor(x);
    let fy = floor(y);
    let wx = g_bspline(x - fx);
    let wy = g_bspline(y - fy);
    let ix = i32(fx);
    let iy = i32(fy);
    let mx = i32(gi.w) - 1;
    let my = i32(gi.h) - 1;
    var v = 0.0;
    for (var j = 0; j < 4; j = j + 1) {
        for (var i = 0; i < 4; i = i + 1) {
            let ux = u32(clamp(ix + i - 1, 0, mx));
            let uy = u32(clamp(iy + j - 1, 0, my));
            v = v + wx[i] * wy[j] * gi_wheight(gi, ux, uy);
        }
    }
    return v + g_height_noise(x, y);
}

// IslandWater::bilinear.
fn g_bilinear(gi: GroundIsland, which: u32, tx: u32, ty: u32, fx: f32, fy: f32) -> f32 {
    return gi_float(gi, which, tx, ty) * (1.0 - fx) * (1.0 - fy) +
        gi_float(gi, which, tx + 1u, ty) * fx * (1.0 - fy) +
        gi_float(gi, which, tx, ty + 1u) * (1.0 - fx) * fy +
        gi_float(gi, which, tx + 1u, ty + 1u) * fx * fy;
}

// The terrain_height interpolation of tile (tx, ty) at (s, t); `water` reads the water's heights.
fn g_terrain(gi: GroundIsland, tx: u32, ty: u32, s: f32, t: f32, water: bool) -> f32 {
    var a: f32;
    var c: f32;
    var b: f32;
    var d: f32;
    if water {
        a = gi_wheight(gi, tx, ty);
        c = gi_wheight(gi, tx + 1u, ty);
        b = gi_wheight(gi, tx, ty + 1u);
        d = gi_wheight(gi, tx + 1u, ty + 1u);
    } else {
        a = gi_height(gi, tx, ty);
        c = gi_height(gi, tx + 1u, ty);
        b = gi_height(gi, tx, ty + 1u);
        d = gi_height(gi, tx + 1u, ty + 1u);
    }
    if gb.flip_diag != 0u {
        if s <= t {
            return a + s * (d - b) + t * (b - a);
        }
        return a + s * (c - a) + t * (d - c);
    }
    if s + t <= 1.0 {
        return a + s * (c - a) + t * (b - a);
    }
    return d + (1.0 - s) * (b - d) + (1.0 - t) * (c - d);
}

// sea::field_at_with without the river branch, as the RGBA8Uint texel (cover, shore, depth,
// flags in bytes 0-3).
fn g_field(gi: GroundIsland, x: f32, y: f32) -> u32 {
    let tx = min(u32(max(x, 0.0)), gi.w - 1u);
    let ty = min(u32(max(y, 0.0)), gi.h - 1u);
    let fx = clamp(x - f32(tx), 0.0, 1.0);
    let fy = clamp(y - f32(ty), 0.0, 1.0);
    let shore_h = bitcast<f32>(gb_dir[gi.base + GROUND_DIR_SHORE_H]);
    let under = g_terrain(gi, tx, ty, fx, fy, true);
    let sea_chunk = gi_bit(gi, GROUND_DIR_SEA, (ty / 8u) * ((gi.w + 7u) / 8u) + tx / 8u);
    let original_water = under < shore_h && sea_chunk;
    let sd = shore_h - g_smooth(gi, x, y);
    var slope = 0.0;
    if sd > -12.0 && sd < 1.5 + 3.0 {
        let e = 0.3;
        let gx = g_smooth(gi, x + e, y) - g_smooth(gi, x - e, y);
        let gy = g_smooth(gi, x, y + e) - g_smooth(gi, x, y - e);
        slope = sqrt(gx * gx + gy * gy) / (2.0 * e);
    }
    let run_max = 2.0 * max(slope, 0.2);
    if !sea_chunk || (!original_water && sd <= -(0.35 + run_max)) {
        return 0u;
    }
    let o = g_bilinear(gi, GROUND_DIR_OPEN, tx, ty, fx, fy);
    let d = g_bilinear(gi, GROUND_DIR_SHORE, tx, ty, fx, fy);
    let slope_q = u32(min(g_round(slope * 2.0), 63.0));
    let cover = 1u + u32(g_round(clamp(o, 0.0, 1.0) * 254.0));
    let flags = select(0u, 1u, original_water) | slope_q << 2u;
    return cover | g_byte(d * 32.0) << 8u | g_byte(128.0 + sd * 4.0) << 16u | flags << 24u;
}

struct GroundPx {
    ground: u32,
    field: u32,
    terrain: u32,
}

fn g_pixel(sx: i32, sy: i32) -> GroundPx {
    let i = u32(sy - gb.rect_y) * gb.rect_w + u32(sx - gb.rect_x);
    let code = atomicLoad(&gb_win[i]);
    if code == 0u {
        return GroundPx(gb.water, GROUND_FIELD_NONE, 0xFFFFu);
    }
    let k = code - 1u;
    let rec = k / 2u;
    let tile = gb_recs[rec * 2u];
    let seg = gb_recs[rec * 2u + 1u] * 9u;
    let island = gb_segs[seg];
    let gi = gi_of(island);
    let off = vec2<i32>(bitcast<i32>(gb_segs[seg + 1u]), bitcast<i32>(gb_segs[seg + 2u]));
    // raster_triangle's interpolation at the pixel centre (island-local).
    let t = g_tri(gi, tile, k % 2u);
    let area = g_edge(t.v0, t.v1, t.v2);
    let sgn = select(-1.0, 1.0, area >= 0.0);
    let n = abs(area);
    let p = vec2<f32>(f32(sx - off.x) + 0.5, f32(sy - off.y) + 0.5);
    let b0 = g_edge(t.v1, t.v2, p) * sgn / n;
    let b1 = g_edge(t.v2, t.v0, p) * sgn / n;
    let b2 = g_edge(t.v0, t.v1, p) * sgn / n;
    let s = clamp(b0 * t.uv0.x + b1 * t.uv1.x + b2 * t.uv2.x, 0.0, 1.0);
    let tt = clamp(b0 * t.uv0.y + b1 * t.uv1.y + b2 * t.uv2.y, 0.0, 1.0);
    // The colour: GroundTextures::cell_pixel at q(s), q(t) of 4096 (GroundCell::texel).
    let gfx = gi_tile(gi, tile % gi.w, tile / gi.w) & 0xFFFFu;
    let texture = gfx >> 8u;
    var ground = gb.water;
    if texture != 0u {
        let layer = gb_tex[texture];
        if layer == 0u {
            ground = 0xFF00FFu;
        } else {
            var a = min(u32(s * 4096.0), 4095u);
            var b = min(u32(tt * 4096.0), 4095u);
            for (var r = 0u; r < (gfx & 3u); r = r + 1u) {
                let na = 4095u - b;
                b = a;
                a = na;
            }
            let pu = min((((gfx & 0xFFu) >> 5u) * 4096u + a) * 256u / (6u * 4096u), 255u);
            let pv = min((((gfx >> 2u) & 7u) * 4096u + b) * 256u / (6u * 4096u), 255u);
            ground = gb_tex[256u + (layer - 1u) * 65536u + pv * 256u + pu];
        }
    }
    // The probe position and the terrain plane (terrain_plane).
    let x = f32(tile % gi.w) + s;
    let y = f32(tile / gi.w) + tt;
    let tx = min(u32(max(x, 0.0)), gi.w - 1u);
    let ty = min(u32(max(y, 0.0)), gi.h - 1u);
    let z = g_terrain(gi, tx, ty, clamp(x - f32(tx), 0.0, 1.0), clamp(y - f32(ty), 0.0, 1.0),
                      false);
    let terrain = u32(clamp(g_round(z * 64.0), 0.0, 65534.0));
    // The sea field (water_field): no IslandWater leaves the no-island texel.
    let flags = gb_dir[gi.base + GROUND_DIR_FLAGS];
    var field = GROUND_FIELD_NONE;
    if (flags & 1u) != 0u {
        let inside = x >= 0.0 && y >= 0.0 && x < f32(gi.w) && y < f32(gi.h);
        if (flags & 2u) != 0u && inside &&
            gi_bit(gi, GROUND_DIR_EMPTY, u32(y) * gi.w + u32(x)) {
            field = 0u;
        } else {
            field = g_field(gi, x, y);
        }
    }
    return GroundPx(ground, field, terrain);
}

// Pass B: one thread per two horizontally adjacent pixels (the terrain plane packs two u16
// per word).
@compute @workgroup_size(8, 8)
fn ground_shade_cs(@builtin(global_invocation_id) gid: vec3<u32>) {
    if gid.x * 2u >= gb.rect_w || gid.y >= gb.rect_h {
        return;
    }
    let sx = gb.rect_x + i32(gid.x * 2u);
    let sy = gb.rect_y + i32(gid.y);
    let i = gid.y * gb.rect_w + gid.x * 2u;
    let p0 = g_pixel(sx, sy);
    gb_ground[i] = p0.ground;
    gb_field[i] = p0.field;
    var t1 = 0xFFFFu;
    if gid.x * 2u + 1u < gb.rect_w {
        let p1 = g_pixel(sx + 1, sy);
        gb_ground[i + 1u] = p1.ground;
        gb_field[i + 1u] = p1.field;
        t1 = p1.terrain;
    }
    gb_terrain[i / 2u] = p0.terrain | t1 << 16u;
}

// ---- RENDER-DIRECT-3 stage 3a2: per-pixel depth-tested & clipped direct objects ----
// Uses hardware Depth32Float (initialized from terrain_view) + 3-phase draw
// (0 = Class::None/shadows, 1 = opaque depth-writing, 2 = translucent/non-writing)
// to render all static depth classes (Class::None, Class::Z via atlas_z, Class::V, Class::H)
// directly from the resident atlas without baking chunk textures.
struct DirectDepthParams {
    view_origin: vec2<i32>,
    d_ca: i32,
    d_cb: i32,
    d_sv: i32,
    d_base: i32,
    d_frac: i32,
    d_sz_corr: i32,
    depth_on: u32,
    phase: u32,
    lift_q8: i32,
    sea_h64: i32,
    base_band: i32,
    keel_on: u32,
    _pad0: u32,
    _pad1: u32,
}
@group(3) @binding(5) var<uniform> dd: DirectDepthParams;
@group(3) @binding(6) var<storage, read> dd_keel: array<i32>;

fn direct_depth_at(y2: i32, h64: i32) -> i32 {
    return dd.d_base - ((dd.d_frac + dd.d_ca * y2 + dd.d_cb * h64) >> 8u);
}

fn d256_to_ndc_z(pd: i32) -> f32 {
    // 2^23 span around dd.d_base maps signed D256 integers monotonically into [0, 1) with
    // exact integer ordering in IEEE 754 Depth32Float across any viewport height.
    return clamp(0.5 + f32(pd - dd.d_base) / 8388608.0, 0.0, 0.99999994);
}

@fragment
fn direct_terrain_depth_fs(@builtin(position) pos: vec4<f32>) -> @builtin(frag_depth) f32 {
    if dd.depth_on == 0u {
        return 1.0;
    }
    let vp = vec2<i32>(floor(pos.xy));
    let tdim = vec2<i32>(textureDimensions(terrain_view));
    if vp.x < 0 || vp.y < 0 || vp.x >= tdim.x || vp.y >= tdim.y {
        return 1.0;
    }
    let th = textureLoad(terrain_view, vp, 0).r;
    if th == CB_NO_TERRAIN {
        return 1.0;
    }
    return d256_to_ndc_z(direct_depth_at(2 * vp.y + 1, i32(th)));
}

struct DirectObjOut {
    @builtin(position) pos: vec4<f32>,
    @location(0) @interpolate(flat) dst: vec2<i32>,
    @location(1) @interpolate(flat) size: vec2<u32>,
    @location(2) @interpolate(flat) src: vec2<i32>,
    @location(3) @interpolate(flat) layer_flags: vec2<u32>,
    @location(4) @interpolate(flat) clip_rect: vec4<i32>,
    @location(5) @interpolate(flat) depth_anchor: vec3<i32>,
}

@vertex
fn direct_obj_vs(
    @builtin(vertex_index) i: u32,
    @location(0) dst_size: vec4<i32>,
    @location(1) src_layer_flags: vec4<u32>,
    @location(2) clip_rect: vec4<i32>,
    @location(3) depth_anchor: vec4<i32>,
) -> DirectObjOut {
    var out: DirectObjOut;
    let dst = dst_size.xy;
    let dsize = vec2<u32>(u32(max(dst_size.z, 0)), u32(max(dst_size.w, 0)));
    var qdst = vec2<f32>(dst);
    var qsize = vec2<f32>(dsize);
    let flags = src_layer_flags.w;
    if (flags & CB_DRAPED_ROAD) != 0u && dd.depth_on != 0u && dd.lift_q8 > 0 {
        let pad = f32(((2304 * dd.lift_q8 + 8192) >> 14u) + 2);
        qdst.y = qdst.y - pad;
        qsize.y = qsize.y + 2.0 * pad;
    }
    out.pos = to_clip(qdst + quad_corner(i) * qsize);
    out.dst = dst;
    out.size = dsize;
    out.src = vec2<i32>(i32(src_layer_flags.x), i32(src_layer_flags.y));
    out.layer_flags = vec2<u32>(src_layer_flags.z, flags);
    out.clip_rect = clip_rect;
    out.depth_anchor = depth_anchor.xyz;
    return out;
}

struct DirectEval {
    color: vec4<f32>,
    pd: i32,
    th: u32,
    lx: i32,
    ly: i32,
    z: f32,
}

fn direct_eval(in: DirectObjOut) -> DirectEval {
    let sp = scene_px(in.pos);
    if sp.x < in.clip_rect.x || sp.y < in.clip_rect.y || sp.x >= in.clip_rect.z ||
       sp.y >= in.clip_rect.w {
        discard;
    }
    let flags = in.layer_flags.y;
    let depth_only = (flags & CB_DEPTH_ONLY) != 0u;
    let shadow = (flags & CB_SHADOW) != 0u;
    let cls = (flags >> CB_DEPTH_CLASS_SHIFT) & 3u;
    let untested = shadow || dd.depth_on == 0u || cls == 0u;
    if dd.phase == 3u {
        if !depth_only || untested || (flags & CB_DEPTH_WRITE) == 0u ||
           (flags & CB_NO_FIG_OCCLUDE) != 0u {
            discard;
        }
    } else {
        if depth_only {
            discard;
        }
        if dd.phase == 0u {
            if !untested {
                discard;
            }
        } else if untested {
            discard;
        }
    }

    let vp = vec2<i32>(floor(in.pos.xy));
    let tdim = vec2<i32>(textureDimensions(terrain_view));
    let in_t = vp.x >= 0 && vp.y >= 0 && vp.x < tdim.x && vp.y < tdim.y;
    let th = select(CB_NO_TERRAIN, textureLoad(terrain_view, vp, 0).r, in_t);

    let draped = (flags & CB_DRAPED_ROAD) != 0u && dd.depth_on != 0u && dd.lift_q8 > 0;
    let lx = sp.x - in.dst.x;
    var ly = sp.y - in.dst.y;
    let fw = i32(in.size.x);
    let fh = i32(in.size.y);
    var c: vec4<f32>;
    if draped {
        if lx < 0 || lx >= fw {
            discard;
        }
        var ly0 = ly;
        var frac = 0u;
        if th != CB_NO_TERRAIN {
            let h_ref64 = i32(64u * ((flags >> 8u) & 0xFFu));
            let raw_dh64 = i32(th) - h_ref64;
            if abs(raw_dh64) > 2304 {
                discard;
            }
            let dh64 = clamp(raw_dh64, -2304, 2304);
            let q14 = dh64 * dd.lift_q8;
            ly0 = ly0 + (q14 >> 14u);
            frac = u32((q14 >> 10u) & 15);
        }
        let c0 = select(vec4<f32>(0.0), textureLoad(atlas, in.src + vec2<i32>(lx, ly0), in.layer_flags.x, 0),
                        ly0 >= 0 && ly0 < fh);
        let c1 = select(vec4<f32>(0.0),
                        textureLoad(atlas, in.src + vec2<i32>(lx, ly0 + 1), in.layer_flags.x, 0),
                        frac != 0u && ly0 + 1 >= 0 && ly0 + 1 < fh);
        if frac == 0u {
            c = c0;
            ly = ly0;
        } else if c0.a > 0.0 && c1.a > 0.0 {
            c = mix(c0, c1, f32(frac) / 16.0);
            ly = select(ly0, ly0 + 1, frac >= 8u);
        } else {
            c = select(c0, c1, frac >= 8u);
            ly = select(ly0, ly0 + 1, frac >= 8u);
        }
    } else {
        if lx < 0 || ly < 0 || lx >= fw || ly >= fh {
            discard;
        }
        c = textureLoad(atlas, in.src + vec2<i32>(lx, ly), in.layer_flags.x, 0);
    }
    if c.a == 0.0 {
        discard;
    }

    if dd.phase == 0u {
        if shadow {
            c = vec4<f32>(0.0, 0.0, 0.0, 96.0 / 255.0);
        }
        return DirectEval(vec4<f32>(c.rgb * c.a, c.a), 0, th, lx, ly, 0.0);
    }

    let a_u8 = u32(round(c.a * 255.0));
    let half_skip = (flags & CB_DEPTH_SKIP_HALF) != 0u && a_u8 == 128u;
    if dd.phase == 3u {
        if half_skip {
            discard;
        }
    } else {
        let writes_z = (flags & CB_DEPTH_WRITE) != 0u && !half_skip && a_u8 == 255u;
        if dd.phase == 1u && !writes_z {
            discard;
        }
        if dd.phase == 2u && writes_z {
            discard;
        }
    }

    var pd = in.depth_anchor.x;
    if cls == 1u {
        let zb = textureLoad(atlas_z, in.src + vec2<i32>(lx, ly), in.layer_flags.x, 0).r;
        let raw_pd = in.depth_anchor.x + 256 * (bitcast<i32>(zb << 24u) >> 24u) +
                     ((dd.d_sz_corr * (ly - in.depth_anchor.y)) >> 8u);
        // Exact whole-u16 AnnoDisplay.dll equivalence: (pd & ~255) <= dz iff (pd >> 8) <= (dz >> 8).
        pd = (raw_pd >> 8u) << 8u;
    } else if cls == 2u {
        pd = in.depth_anchor.x + ((dd.d_sv * (ly - in.depth_anchor.y)) >> 8u);
    } else {
        if draped && th != CB_NO_TERRAIN {
            pd = direct_depth_at(2 * vp.y + 1, i32(th) + CB_FLAT_SLACK64);
        } else {
            pd = direct_depth_at(2 * vp.y + 1,
                                 i32(64u * ((flags >> 8u) & 0xFFu)) + CB_FLAT_SLACK64);
        }
    }
    if (flags & CB_COAST_SLACK) != 0u && th != CB_NO_TERRAIN {
        let h64 = i32(64u * ((flags >> 8u) & 0xFFu));
        if i32(th) > h64 &&
           (i32(th) < h64 + 1024 || (i32(th) <= 3072 && i32(th) <= h64 + 1024)) {
            let coast_dz = direct_depth_at(2 * vp.y + 1, h64);
            if pd <= coast_dz {
                pd = min(pd, direct_depth_at(2 * vp.y + 1, i32(th)));
            }
        }
    }
    return DirectEval(vec4<f32>(c.rgb * c.a, c.a), pd, th, lx, ly, d256_to_ndc_z(pd));
}

struct DirectFragOut {
    @location(0) color: vec4<f32>,
    @builtin(frag_depth) z: f32,
}

@fragment
fn direct_obj_fs(in: DirectObjOut) -> DirectFragOut {
    let ev = direct_eval(in);
    return DirectFragOut(ev.color, ev.z);
}

struct DirectMrtOut {
    @location(0) color: vec4<f32>,
    @location(1) obj_depth: vec4<u32>,
    @location(2) base: vec4<u32>,
    @location(3) submerged: vec4<u32>,
    @builtin(frag_depth) z: f32,
}

@fragment
fn direct_obj_mrt_fs(in: DirectObjOut) -> DirectMrtOut {
    let ev = direct_eval(in);
    let flags = in.layer_flags.y;
    let vp = vec2<i32>(floor(in.pos.xy));

    var front = 0u;
    if (dd.phase == 1u || dd.phase == 3u) && dd.depth_on != 0u &&
       (flags & CB_NO_FIG_OCCLUDE) == 0u {
        let ref_h = select(i32(ev.th), 0, ev.th == CB_NO_TERRAIN);
        let ref_dz = direct_depth_at(2 * vp.y + 1, ref_h);
        if ev.pd < ref_dz {
            front = min(u32((ref_dz - ev.pd + 8) >> 4u), 65535u);
        }
    }

    var base_val = 255u;
    if (dd.phase == 1u || dd.phase == 2u) && dd.keel_on != 0u && (flags & CB_TRACK_BASE) != 0u {
        let kidx = u32(in.depth_anchor.z) + u32(ev.lx);
        if kidx < arrayLength(&dd_keel) {
            let keel = dd_keel[kidx];
            if keel + dd.base_band >= in.depth_anchor.y {
                base_val = u32(clamp(keel - ev.ly, 0, 254));
            }
        }
    }

    var sub_val = 0u;
    if (dd.phase == 1u || dd.phase == 2u) && dd.depth_on != 0u &&
       direct_depth_at(2 * vp.y + 1, dd.sea_h64) <= ev.pd {
        sub_val = 1u;
    }

    return DirectMrtOut(ev.color, vec4<u32>(front, 0u, 0u, 0u), vec4<u32>(base_val, 0u, 0u, 0u),
                        vec4<u32>(sub_val, 0u, 0u, 0u), ev.z);
}
