// Local perturbation of a steady baked river. Subtract the numerical flux
// of that steady state before each update so the renderer does not drain or
// accelerate the river even where the baked depth, slope and velocity vary.
struct RiverDynamicField {
    origin: vec2<f32>,
    size: vec2<u32>,
    inv_cell: f32,
    pad0: f32,
    pad1: f32,
    pad2: f32,
    cells: array<vec4<f32>>,
}

@group(0) @binding(0) var<storage, read> previous: RiverDynamicField;
@group(0) @binding(1) var<storage, read_write> next: RiverDynamicField;
// (depth, baked velocity x/y, local forcing strength)
@group(0) @binding(2) var<storage, read> base: array<vec4<f32>>;
struct RiverStep {
    clock: vec4<f32>,
    // World-cell origin, side and cells per tile of the coastal ring.
    coast: vec4<f32>,
}
@group(0) @binding(3) var<uniform> step_data: RiverStep;
@group(0) @binding(4) var tide_state: texture_2d<f32>;
@group(0) @binding(5) var tide_depth: texture_2d<f32>;

const GRAVITY: f32 = 3.0;

struct State {
    // Conservative variables (depth, momentum x/y).
    baked: vec3<f32>,
    full: vec3<f32>,
}

fn state_at(base_cell: vec4<f32>, perturb: vec4<f32>) -> State {
    let h = max(0.5 * base_cell.x, base_cell.x + perturb.z);
    return State(vec3<f32>(base_cell.x, base_cell.x * base_cell.yz),
                 vec3<f32>(h, h * (base_cell.yz + perturb.xy)));
}

fn neighbor(p: vec2<i32>, center: State, axis: vec2<f32>) -> State {
    if all(p >= vec2<i32>(0)) && all(p < vec2<i32>(previous.size)) {
        let i = u32(p.y) * previous.size.x + u32(p.x);
        let baked = base[i];
        if baked.x > 0.0 {
            return state_at(baked, previous.cells[i]);
        }
    }
    // Reflect the entire normal momentum through the dry or out-of-grid
    // face. Both fluxes have zero mass transport there.
    let flip = vec3<f32>(1.0, vec2<f32>(1.0) - 2.0 * axis);
    return State(center.baked * flip, center.full * flip);
}

fn flux(a: vec3<f32>, b: vec3<f32>, axis: vec2<f32>) -> vec3<f32> {
    let va = dot(a.yz, axis) / a.x;
    let vb = dot(b.yz, axis) / b.x;
    let speed = max(abs(va) + sqrt(GRAVITY * a.x), abs(vb) + sqrt(GRAVITY * b.x));
    let pressure = 0.5 * GRAVITY * (a.x * a.x + b.x * b.x) * axis;
    return 0.5 * (va * a + vb * b + vec3<f32>(0.0, pressure) - speed * (b - a));
}

fn residual(a: State, b: State, axis: vec2<f32>) -> vec3<f32> {
    return flux(a.full, b.full, axis) - flux(a.baked, b.baked, axis);
}

@compute @workgroup_size(8, 8)
fn advance(@builtin(global_invocation_id) id: vec3<u32>) {
    let clock = step_data.clock;
    if any(id.xy >= previous.size) {
        return;
    }
    let i = id.y * previous.size.x + id.x;
    let baked = base[i];
    if baked.x <= 0.0 {
        next.cells[i] = vec4<f32>(0.0);
        return;
    }
    let p = vec2<i32>(id.xy);
    let x = vec2<i32>(1, 0);
    let y = vec2<i32>(0, 1);
    let axis_x = vec2<f32>(x);
    let axis_y = vec2<f32>(y);
    let center = state_at(baked, previous.cells[i]);
    let divergence = residual(center, neighbor(p + x, center, axis_x), axis_x)
                   - residual(neighbor(p - x, center, axis_x), center, axis_x)
                   + residual(center, neighbor(p + y, center, axis_y), axis_y)
                   - residual(neighbor(p - y, center, axis_y), center, axis_y);
    let updated = center.full - clock.x * previous.inv_cell * divergence;
    let eta_limit = min(0.08, 0.45 * baked.x);
    let eta = clamp(updated.x - baked.x, -eta_limit, eta_limit);
    let velocity = updated.yz / (baked.x + eta) - baked.yz;
    let edge = min(id.xy, previous.size - vec2<u32>(1u) - id.xy);
    let mask = smoothstep(0.0, 12.0, f32(min(edge.x, edge.y)));
    let tile = previous.origin + (vec2<f32>(id.xy) + 0.5) / previous.inv_cell;
    let speed = length(baked.yz);
    let perpendicular = vec2<f32>(-baked.z, baked.y) / max(speed, 0.07);
    // Alternating transverse forcing feeds resolved oscillations where the
    // baked obstacle and slope fields mark potentially unsteady flow.
    let phase = dot(tile, vec2<f32>(8.1, 5.3)) + 6.2831853 * fract(clock.y * 1.75);
    let strength = select(baked.w, -1.0 - baked.w, baked.w < 0.0);
    let forcing = 0.70 * strength * min(speed, 1.0) * sin(phase) * perpendicular;
    let damping = 1.0 - clock.x * (0.25 + 8.0 * (1.0 - mask));
    let dv = clamp(damping * velocity + clock.x * mask * forcing,
                   vec2<f32>(-0.35), vec2<f32>(0.35));
    var result = vec3<f32>(dv, damping * eta);
    let coast = step_data.coast;
    if baked.w < 0.0 && coast.z > 0.0 && speed > 0.001 {
        // Sample just seaward of this open face. Never wrap an out-of-view
        // coordinate to the opposite side of the scrolling wave window.
        let outward = baked.yz / speed;
        let world = floor((tile + outward * max(0.375, 1.5 / coast.w)) * coast.w);
        let local = world - coast.xy;
        if all(local >= vec2<f32>(1.0)) && all(local < vec2<f32>(coast.z - 1.0)) {
            let texel = vec2<i32>(world - coast.z * floor(world / coast.z));
            let sea = textureLoad(tide_state, texel, 0);
            let depth = textureLoad(tide_depth, texel, 0).x + sea.x;
            // Relax only the incoming characteristic. The outgoing current
            // remains free to exit. Heights convert from HEIGHT to tiles.
            let wave_speed = sqrt(GRAVITY * baked.x);
            let impedance = wave_speed / baked.x;
            let jump = dot(sea.yz - result.xy, outward) -
                       impedance * (0.04 * sea.x - result.z);
            let weight = smoothstep(0.02, 0.5, depth) * mask *
                          clamp((wave_speed - speed) * clock.x * previous.inv_cell, 0.0, 0.5);
            let delta = 0.5 * weight * jump;
            result = vec3<f32>(clamp(result.xy + delta * outward, vec2<f32>(-0.35), vec2<f32>(0.35)),
                               clamp(result.z - delta / impedance, -eta_limit, eta_limit));
        }
    }
    next.cells[i] = vec4<f32>(result, mask);
}
