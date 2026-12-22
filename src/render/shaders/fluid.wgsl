// Coastal wave simulation (enhanced water, render-only). Same arithmetic
// as the CPU reference `fluid.rs` (`FluidGrid::step`); model and units are
// documented there and in "Wave simulation".
//
// Storage is a ring buffer: world cell (x, y) lives at texel
// (x mod size, y mod size). Each thread handles one texel and derives its
// world cell from the window origin.

struct Params {
    // g, depth_cap, min_depth, dt
    a: vec4<f32>,
    // damping, friction, break_ratio, break_rate
    b: vec4<f32>,
    // foam_gain, foam decay factor per step, force_depth.0, force_depth.1
    c: vec4<f32>,
    // force_rate, sponge_cells, infiltration, deep_speed / depth_cap
    d: vec4<f32>,
    // max_speed, swash_foam, break_min_depth, ship_full_depth
    e: vec4<f32>,
    // per swell component: (kx, ky, omega, phase), (amplitude, 0, 0, 0)
    comps: array<vec4<f32>, 16>,
}

struct Step {
    origin: vec2<i32>,
    size: i32,
    bin_cells: i32,
    cpt: f32,
    t: f32,
    bin_stride: i32,
    _q: f32,
}

@group(0) @binding(0) var<uniform> P: Params;
@group(0) @binding(1) var<uniform> S: Step;
@group(0) @binding(2) var src: texture_2d<f32>;
@group(0) @binding(3) var dst: texture_storage_2d<rgba32float, write>;
@group(0) @binding(4) var bathy: texture_2d<f32>;

// Ships acting on the water (fluid.hpp ShipWake): head = (count, wave gain, min speed, stern
// share); per ship
// items[2 i] = (x, y, vx, vy) in tiles and tiles / s, items[2 i + 1] = (half length, half width, 0, 0).
struct Ships {
    head: vec4<f32>,
    items: array<vec4<f32>, 32>,
}
@group(0) @binding(5) var<uniform> SH: Ships;

// The window being replaced (resample_state only): its origin, size and cells per tile, and its state.
struct Old {
    origin: vec2<i32>,
    size: i32,
    cpt: f32,
}
@group(0) @binding(6) var<uniform> OLD: Old;
@group(0) @binding(7) var prev: texture_2d<f32>;
@group(0) @binding(8) var<storage, read> outlets: array<u32>;

// Euclidean remainder (n > 0) with non-negative operands only: WGSL defines
// % for negative operands, but backends that translate to GLSL (wgpu's GL
// backend) inherit GLSL's undefined result, which llvmpipe got wrong for all
// but powers of two (CI, 2026-10-18).
fn wrapi(v: i32, n: i32) -> i32 {
    if v >= 0 {
        return v % n;
    }
    return n - 1 - (-(v + 1)) % n;
}

fn texel(x: i32, y: i32) -> vec2<i32> {
    return vec2<i32>(wrapi(x, S.size), wrapi(y, S.size));
}

fn depth_at(x: i32, y: i32) -> f32 {
    return textureLoad(bathy, texel(x, y), 0).r;
}

fn state_at(x: i32, y: i32) -> vec4<f32> {
    return textureLoad(src, texel(x, y), 0);
}

fn cell_centre(x: i32, y: i32) -> vec2<f32> {
    return (vec2<f32>(f32(x), f32(y)) + 0.5) / S.cpt;
}

fn sstep(a: f32, b: f32, x: f32) -> f32 {
    let t = clamp((x - a) / (b - a), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// fluid::forcing: (eta, u, v) of the incoming swell.
fn forcing(p: vec2<f32>, t: f32) -> vec3<f32> {
    var r = vec3<f32>(0.0);
    for (var n = 0; n < 8; n++) {
        let k = P.comps[2 * n];
        let amp = P.comps[2 * n + 1].x;
        let e = amp * cos(k.x * p.x + k.y * p.y - k.z * t + k.w);
        let kn = max(sqrt(k.x * k.x + k.y * k.y), 1e-6);
        r += vec3<f32>(e, e * P.d.w * k.x / kn, e * P.d.w * k.y / kn);
    }
    return r;
}

// fluid::ship_term: elevation rate of the ships at tile position p.
fn ship_term(p: vec2<f32>) -> f32 {
    var r = 0.0;
    let n = i32(SH.head.x);
    for (var i = 0; i < n; i++) {
        let a0 = SH.items[2 * i];
        let a1 = SH.items[2 * i + 1];
        let speed = length(a0.zw);
        if speed < SH.head.z {
            continue;
        }
        let dir = a0.zw / speed;
        let rel = p - a0.xy;
        let a = dot(rel, dir);
        let b = -rel.x * dir.y + rel.y * dir.x;
        let la = a1.x;
        let wb = a1.y;
        let u = a / la;
        if u <= -1.0 || u >= 1.0 {
            continue; // nothing ahead of the stem or behind the stern
        }
        let w = b / wb;
        var lengthwise = 4.0 * u * (1.0 - u * u);
        if u <= 0.0 {
            lengthwise *= SH.head.w;
        }
        r += SH.head.y * speed / la * lengthwise * exp(-w * w);
    }
    return r;
}

fn face_h(a: f32, b: f32) -> f32 {
    return clamp(0.5 * (a + b), P.a.z, P.a.y);
}

fn edge_distance(x: i32, y: i32) -> f32 {
    let lx = x - S.origin.x;
    let ly = y - S.origin.y;
    return f32(min(min(lx, ly), min(S.size - 1 - lx, S.size - 1 - ly)));
}

fn force_factor(x: i32, y: i32, h: f32) -> f32 {
    let sponge = sstep(P.d.y, 0.0, edge_distance(x, y));
    let deep = sstep(P.c.z, P.c.w, h);
    return max(min(deep * P.d.x * P.a.w, 1.0), sponge);
}

// World cell of the thread's texel.
fn world_cell(id: vec2<u32>) -> vec2<i32> {
    let g = vec2<i32>(id);
    return vec2<i32>(
        S.origin.x + wrapi(g.x - S.origin.x, S.size),
        S.origin.y + wrapi(g.y - S.origin.y, S.size),
    );
}

const WET: f32 = 0.02;

// A face from cell (x, y) towards neighbour (nx, ny): new velocity after
// the pressure step; zero where the higher surface does not reach above
// the higher bed (wet/dry).
fn face_vel(vel: f32, eta: f32, h: f32, nx: i32, ny: i32) -> f32 {
    let s_r = state_at(nx, ny).x;
    let b = max(-h, -depth_at(nx, ny));
    let d = max(eta, s_r) - b;
    if d <= WET {
        return 0.0;
    }
    let dt = P.a.w;
    let dx = 1.0 / S.cpt;
    var v = vel - P.a.x * dt * (s_r - eta) / dx;
    v /= 1.0 + dt * (P.b.x + P.b.y / max(d, P.a.z));
    return clamp(v, -P.e.x, P.e.x);
}

struct MouthSource {
    // Surface-height rate, horizontal momentum rate, and impact acceleration.
    mass: f32,
    momentum: vec2<f32>,
    impact: vec2<f32>,
    transport: f32,
    aeration: f32,
}

fn mouth_source(x: i32, y: i32, with_momentum: bool) -> MouthSource {
    var r = MouthSource(0.0, vec2<f32>(0.0), vec2<f32>(0.0), 0.0, 0.0);
    let bin = (vec2<i32>(x, y) - S.origin) / S.bin_cells;
    let key = u32(2 * (bin.y * S.bin_stride + bin.x));
    let count = outlets[key + 1u];
    if count == 0u {
        return r;
    }
    let edge = sstep(2.0, max(3.0, P.d.y), edge_distance(x, y));
    let p = cell_centre(x, y);
    let offset = outlets[key];
    for (var i = 0u; i < count; i++) {
        let j = offset + 8u * i;
        let pos = vec2<f32>(bitcast<f32>(outlets[j]), bitcast<f32>(outlets[j + 1u]));
        let dir = vec2<f32>(bitcast<f32>(outlets[j + 2u]), bitcast<f32>(outlets[j + 3u]));
        let width = bitcast<f32>(outlets[j + 4u]);
        let across = vec2<f32>(-dir.y, dir.x);
        let rel = p - pos;
        let a = dot(rel, dir);
        let b = dot(rel, across);

        // A compact seaward jet. The widening cross-section integrates to one
        // across the fan and the parabolic longitudinal profile integrates to one.
        let reach = 1.0 + 2.0 * width;
        let along = clamp(a / reach, 0.0, 1.0);
        let half_width = max(0.65 / S.cpt, 0.55 * width) + 0.30 * max(a, 0.0);
        let cross = clamp(b / half_width, -1.0, 1.0);
        let shape = 4.5 * along * (1.0 - along) * (1.0 - cross * cross);
        let speed = min(bitcast<f32>(outlets[j + 6u]), P.e.x);
        // Conversion from tiles of water depth to HEIGHT units (0.04 tile/unit).
        let discharge = min(bitcast<f32>(outlets[j + 5u]), 2.0 * width * speed);
        // The receiving head brakes a low outlet at a crest. The minimum
        // depth in this rating curve avoids singularities for a weak jet.
        // A free-falling sheet stays independent of pool head until drowned.
        let drop = clamp(bitcast<f32>(outlets[j + 7u]), 0.0, 1.0);
        let receiving = state_at(x, y);
        let head = receiving.x;
        let effective = mix(head, max(head - 25.0 * drop, 0.0), smoothstep(0.0, 0.12, drop));
        let depth = max(P.a.z, 25.0 * discharge / max(0.001, width * speed));
        let response = sqrt(clamp(1.0 - 2.0 * P.a.x * effective /
                                  (speed * speed + P.a.x * depth), 0.04, 1.96));
        let mass = 25.0 * response * discharge * shape / (reach * half_width);
        r.mass += mass;
        if !with_momentum {
            continue;
        }
        let opposing = smoothstep(0.0, 0.8, -dot(receiving.yz, dir));
        r.aeration += mass * (0.46 * smoothstep(0.0, 0.40, drop) * (1.0 - along) +
                              0.35 * opposing);
        r.momentum += mass * min(P.e.x, speed * response) *
                      (dir + across * (0.35 * cross)) * (1.0 - 0.45 * along);

        // Local nonlinear shallow-water transport extends beyond the source
        // footprint, tapering back to the coastal wave solver.
        let radius = 3.0 + 4.0 * width;
        let distance = length(rel - dir * (0.6 * reach));
        r.transport = max(r.transport, sstep(radius, 0.55 * radius, distance));

        // A plunging jet drives an alternating radial impulse. The continuity
        // pass propagates the resulting crests and troughs in the same sea state.
        if drop > 0.0 {
            let impact_rel = rel - dir * min(0.35 * reach, 1.5);
            let rad = length(impact_rel);
            let fall = sstep(2.0, 0.0, rad);
            let phase = S.t * (6.0 + 2.0 * speed) + dot(pos, vec2<f32>(0.61, 0.47));
            let pulse = min(3.0, 5.0 * discharge * drop) * sin(phase);
            r.impact += fall * pulse * impact_rel / max(rad, 0.3);
        }
    }
    // A cap also bounds coincident sources and small/partly dry inlet cells.
    let scale = edge * min(1.0, 2.5 / max(0.001, r.mass));
    return MouthSource(r.mass * scale, r.momentum * scale,
                       clamp(r.impact, vec2<f32>(-3.0), vec2<f32>(3.0)) * edge,
                       r.transport * edge, r.aeration * scale);
}

// Donor-cell discretization of (u dot grad) u on the staggered faces.
// The tangential advecting speed is averaged onto each face. Limiting the
// sum of the Courant weights keeps the update a convex blend.
fn transport_delta(w: vec2<i32>, s: vec2<f32>) -> vec2<f32> {
    let x = w.x;
    let y = w.y;
    let east = state_at(x + 1, y).yz;
    let west = state_at(x - 1, y).yz;
    let north = state_at(x, y + 1).yz;
    let south = state_at(x, y - 1).yz;
    let v_at_u = 0.25 * (s.y + east.y + south.y + state_at(x + 1, y - 1).z);
    let u_at_v = 0.25 * (s.x + north.x + west.x + state_at(x - 1, y + 1).y);
    let a = vec2<f32>(s.x, u_at_v);
    let b = vec2<f32>(v_at_u, s.y);
    let upstream_x = select(east, west, a >= vec2<f32>(0.0));
    let upstream_y = select(north, south, b >= vec2<f32>(0.0));
    let dt_dx = P.a.w * S.cpt;
    let weight = min(vec2<f32>(dt_dx), 0.55 / max(abs(a) + abs(b), vec2<f32>(0.001)));
    return weight * (abs(a) * (upstream_x - s) + abs(b) * (upstream_y - s));
}

fn inlet_face(v: f32, h: f32, nh: f32, eta: f32, neta: f32,
              mass: f32, momentum: f32, impact: f32, advection: f32) -> f32 {
    let d = min(eta + h, neta + nh);
    if d <= WET {
        return v;
    }
    let dt = P.a.w;
    let mixture = v + advection;
    let v_new = (mixture * d + dt * momentum) / (d + dt * mass) + dt * impact;
    return clamp(v_new, -P.e.x, P.e.x);
}

// Pass A: velocities (FluidGrid::step, first loop).
@compute @workgroup_size(8, 8)
fn vel_step(@builtin(global_invocation_id) id: vec3<u32>) {
    if i32(id.x) >= S.size || i32(id.y) >= S.size {
        return;
    }
    let w = world_cell(id.xy);
    let x = w.x;
    let y = w.y;
    let dt = P.a.w;
    let dx = 1.0 / S.cpt;
    let h = depth_at(x, y);
    let s = state_at(x, y);
    var u = face_vel(s.y, s.x, h, x + 1, y);
    var v = face_vel(s.z, s.x, h, x, y + 1);
    let f = force_factor(x, y, h);
    if f > 0.0 && h > WET {
        let p = cell_centre(x, y);
        let half = 0.5 * dx;
        let fu = forcing(vec2<f32>(p.x + half, p.y), S.t).y;
        let fv = forcing(vec2<f32>(p.x, p.y + half), S.t).z;
        u += (fu - u) * f;
        v += (fv - v) * f;
    }
    var foam = s.w;
    if S.bin_cells != 0 && h > WET {
        let inlet = mouth_source(x, y, true);
        // Pass B advects this impact foam with the local current and swell.
        foam += P.a.w * inlet.aeration * max(0.0, 1.0 - foam);
        if inlet.transport > 0.0 {
            let delta = transport_delta(w, s.yz) * inlet.transport;
            u = inlet_face(u, h, depth_at(x + 1, y), s.x, state_at(x + 1, y).x,
                           inlet.mass, inlet.momentum.x, inlet.impact.x, delta.x);
            v = inlet_face(v, h, depth_at(x, y + 1), s.x, state_at(x, y + 1).x,
                           inlet.mass, inlet.momentum.y, inlet.impact.y, delta.y);
        }
    }
    textureStore(dst, vec2<i32>(id.xy), vec4<f32>(s.x, u, v, foam));
}

fn total(x: i32, y: i32) -> f32 {
    return clamp(state_at(x, y).x + depth_at(x, y), 0.0, P.a.y);
}

fn flux(vel: f32, fx: i32, fy: i32, tx: i32, ty: i32) -> f32 {
    if vel > 0.0 {
        return vel * total(fx, fy);
    }
    return vel * total(tx, ty);
}

// Pass B: elevation from upwind fluxes, dry floor, breaking, foam.
@compute @workgroup_size(8, 8)
fn eta_step(@builtin(global_invocation_id) id: vec3<u32>) {
    if i32(id.x) >= S.size || i32(id.y) >= S.size {
        return;
    }
    let w = world_cell(id.xy);
    let x = w.x;
    let y = w.y;
    let dt = P.a.w;
    let h = depth_at(x, y);
    let s = state_at(x, y);
    var eta = s.x;
    let ul = state_at(x - 1, y).y;
    let vu = state_at(x, y - 1).z;
    // Foam drifts with the flow (fluid.rs: semi-Lagrangian).
    let bx = f32(x) - 0.5 * (s.y + ul) * dt * S.cpt;
    let by = f32(y) - 0.5 * (s.z + vu) * dt * S.cpt;
    let fx0 = floor(bx);
    let fy0 = floor(by);
    let ffx = bx - fx0;
    let ffy = by - fy0;
    let ix = i32(fx0);
    let iy = i32(fy0);
    var foam = (state_at(ix, iy).w * (1.0 - ffx) + state_at(ix + 1, iy).w * ffx) * (1.0 - ffy)
        + (state_at(ix, iy + 1).w * (1.0 - ffx) + state_at(ix + 1, iy + 1).w * ffx) * ffy;
    let div = (flux(s.y, x, y, x + 1, y) - flux(ul, x - 1, y, x, y))
        + (flux(s.z, x, y, x, y + 1) - flux(vu, x, y - 1, x, y));
    eta -= dt * div / (1.0 / S.cpt);
    if h <= 0.0 {
        eta -= dt * P.d.z;
    }
    if SH.head.x > 0.5 && h > WET {
        eta += dt * clamp(h / P.e.w, 0.0, 1.0) * ship_term(cell_centre(x, y));
    }
    if S.bin_cells != 0 && h > WET {
        eta += dt * mouth_source(x, y, false).mass;
    }
    eta = max(eta, -h);
    let d = eta + h;
    if h > P.e.z {
        let lim = P.b.z * h;
        if eta > lim {
            let ex = (eta - lim) * min(P.b.w * dt, 1.0);
            eta -= ex;
            foam += ex * P.c.x;
        }
    } else if d > WET && h <= P.a.z {
        let speed = 0.5 * (abs(s.y) + abs(ul) + abs(s.z) + abs(vu));
        foam += dt * P.e.y * speed;
    }
    foam *= P.c.y;
    foam = max(foam, 0.0);
    let f = force_factor(x, y, h);
    if f > 0.0 && h > WET {
        let fe = forcing(cell_centre(x, y), S.t).x;
        eta += (max(fe, -h) - eta) * f;
    }
    textureStore(dst, vec2<i32>(id.xy), vec4<f32>(eta, s.y, s.z, foam));
}

fn prev_at(x: i32, y: i32) -> vec4<f32> {
    return textureLoad(prev, vec2<i32>(wrapi(x, OLD.size), wrapi(y, OLD.size)), 0);
}

// Uniform cubic B-spline weights of the four samples around a point at fraction t past the second.
fn bspline(t: f32) -> vec4<f32> {
    let s = 1.0 - t;
    return vec4<f32>(s * s * s, 3.0 * t * t * t - 6.0 * t * t + 4.0,
                     -3.0 * t * t * t + 3.0 * t * t + 3.0 * t + 1.0, t * t * t) / 6.0;
}

// A window replaced by one of other cells per tile or size (a zoom): the new window starts from the
// state of the old one where the old one has cells (two cells in from its edge); elsewhere, and on
// land, from the new window's own initial state (`src`, a copy of what the host uploaded). Without
// this every zoom restarted the waves at rest and a ship's wake vanished.
// Into finer cells (a zoom in) the elevation and the velocities are a cubic B-spline of the old
// cells, smooth with its slope, and no foam is carried: bilinear, the surface had a kink at every
// old cell's edge, which the lighting drew as steps a coarse cell wide, and the far levels' surf
// (one cell per tile) came in as white blobs off the shore (owner playtest 2026-11-03, round 6).
// The fine window's own surf starts where its waves break. Into cells as fine or coarser, bilinear
// (at equal cells it is the old state exactly).
@compute @workgroup_size(8, 8)
fn resample_state(@builtin(global_invocation_id) id: vec3<u32>) {
    if i32(id.x) >= S.size || i32(id.y) >= S.size {
        return;
    }
    let w = world_cell(id.xy);
    var out = textureLoad(src, vec2<i32>(id.xy), 0);
    let h = depth_at(w.x, w.y);
    if h > WET {
        let q = (vec2<f32>(f32(w.x), f32(w.y)) + 0.5) / S.cpt * OLD.cpt - vec2<f32>(0.5);
        let i0 = vec2<i32>(floor(q));
        let f = q - vec2<f32>(i0);
        let lo = OLD.origin + vec2<i32>(2);
        let hi = OLD.origin + vec2<i32>(OLD.size - 3);
        if i0.x >= lo.x && i0.y >= lo.y && i0.x <= hi.x && i0.y <= hi.y {
            if OLD.cpt < S.cpt {
                let wx = bspline(f.x);
                let wy = bspline(f.y);
                var m = vec4<f32>(0.0);
                for (var j = 0; j < 4; j++) {
                    var row = vec4<f32>(0.0);
                    for (var i = 0; i < 4; i++) {
                        row += wx[i] * prev_at(i0.x + i - 1, i0.y + j - 1);
                    }
                    m += wy[j] * row;
                }
                out = vec4<f32>(max(m.x, -h), m.y, m.z, out.w);
            } else {
                let a = prev_at(i0.x, i0.y);
                let b = prev_at(i0.x + 1, i0.y);
                let c = prev_at(i0.x, i0.y + 1);
                let d = prev_at(i0.x + 1, i0.y + 1);
                let m = mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
                out = vec4<f32>(max(m.x, -h), m.y, m.z, max(m.w, 0.0));
            }
        }
    }
    textureStore(dst, vec2<i32>(id.xy), out);
}
