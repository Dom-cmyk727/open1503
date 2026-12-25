// Ragdolls out of the game's own pictures (showcase engine, no dependencies; runs in a page and in node).
//
// Every soldier frame exists from 8 sides, drawn by one camera. carve() cuts the 3D body that explains
// all 8 pictures of the exact frame a soldier died in, colours it from those pictures and finds its
// limbs. Ragdoll simulates the limbs. draw() photographs the result with the game's camera and sun, so
// the first picture of a fall IS the game's sprite and everything after it is the same soldier.
//
// Units: px0 = pixels of zoom group 0; a tile is TILE px0 along its edge. Body axes: X forward, Y left,
// Z up, origin on the ground. World axes: the game's tile axes, view turned by quarter turns.
'use strict';
(function (root) {
const TILE = 84 / Math.SQRT2, HALF = Math.SQRT1_2;
const TILE_W = [84, 42, 20];
const SE = 0.5, CE = Math.sqrt(3) / 2;      // the game's camera looks down at 30 degrees
const SUN_X = -0.35, SUN_Y = -0.5;          // screen shift of a shadow per px of height, fitted to the original shadows
const SHADOW = 0.375;                       // iso::SHADOW
// The artists' lamp, screen right / towards the viewer / up, and how bright it leaves a surface. Fitted to spots seen
// in several of the 8 pictures. A turning body is relit with it; in its first picture every factor is 1.
const LAMP = [.682, .533, .5], AMBIENT = 1.2;
const shade = (r, n, u) => AMBIENT + Math.max(0, r * LAMP[0] + n * LAMP[1] + u * LAMP[2]);

// ---------------------------------------------------------------- pictures

class Art {
    constructor(buffer) {
        const n = new DataView(buffer).getUint32(0, true);
        this.kinds = JSON.parse(new TextDecoder().decode(new Uint8Array(buffer, 4, n)));
        this.bytes = new Uint8Array(buffer, 4 + n);
        this.cache = new Map();
    }
    /** One picture {w, h, ax, ay, px: RGBA as little-endian u32, 0 = clear}. `colour` = player colour. */
    frame(kind, act, group, facing, i, colour, shadow) {
        const key = `${kind},${act},${group},${facing},${i},${shadow ? 's' : colour}`;
        let out = this.cache.get(key);
        if (out) return out;
        const k = this.kinds[kind], s = k.sets[act];
        const [w, h, ax, ay, off, len, fmt, pal] = (shadow ? s.shadow : s.frames)[group][facing * s.fpf + i];
        const px = new Uint32Array(w * h), d = this.bytes, c = k.pal[pal];
        const step = { BSH_ALPHA: 0, BSH_RGBV: 1, BSH_RGBAV: 1, BSH_RGBZ: 2, BSH_RGBAZ: 2 }[fmt];
        const levels = fmt.startsWith('BSH_RGBA');
        for (let p = off, x = 0, y = 0; p < off + len;) {      // row RLE, docs/formats/figuren.md
            const b = d[p++];
            if (b >= 0xfe) { ++y; x = 0; continue; }
            x += b;
            const n = levels ? d[p++] & 63 : d[p++];
            for (let j = 0; j < n; ++j, ++x, p += step) {
                if (!step) { px[y * w + x] = 0xff000000; continue; }
                const q = d[p + step - 1] * 3;
                let r = c[q], g = c[q + 1], u = c[q + 2];
                if (colour && g * g > Math.trunc(1.5 * (r * r + u * u))) {   // assets::recolour
                    const m = Math.min(3 * Math.trunc(.3333 * r + .3333 * g + .3333 * u), 255);
                    [r, g, u] = colour.map(v => Math.trunc(v * m / 255));
                }
                px[y * w + x] = (0xff000000 | u << 16 | g << 8 | r) >>> 0;
            }
        }
        this.cache.set(key, out = { w, h, ax, ay, px });
        return out;
    }
}

// ---------------------------------------------------------------- the body in the pictures

const HEAD = 0, CHEST = 1, HIPS = 2, ARM_L = 3, ARM_R = 4, FORE_L = 5, FORE_R = 6,
    THIGH_L = 7, THIGH_R = 8, SHIN_L = 9, SHIN_R = 10, WEAPON = 11;
// Particles: the joints the physics moves.
const P = { head: 0, neck: 1, shL: 2, shR: 3, hipL: 4, hipR: 5, elL: 6, elR: 7, haL: 8, haR: 9, knL: 10, knR: 11, ftL: 12, ftR: 13, wA: 14, wB: 15 };

/** Ground axes of the body seen as facing `k` of 8: screen right and towards the viewer, per body X and Y. */
function facingAxes(k) {
    const a = k * Math.PI / 4, c = Math.cos(a), s = Math.sin(a);
    // forward (-cos a, sin a), left (-sin a, -cos a); right = (y - x) / sqrt2, near = (x + y) / sqrt2
    return { rx: (s + c) * HALF, ry: (s - c) * HALF, nx: (s - c) * HALF, ny: -(s + c) * HALF };
}

/**
 * The 3D body behind frame `i` of `act`, for zoom group `group`; `ref` is the facing on screen, whose
 * picture draw() must reproduce exactly. `like` (the group-0 body) hands its skeleton to the other groups.
 */
function carve(art, kind, act, i, group, ref, colour, like) {
    const V = [];
    for (let k = 0; k < 8; ++k) {
        const v = { ...art.frame(kind, act, group, k, i, colour), ...facingAxes(k) };
        v.lo = new Int16Array(v.w).fill(v.h); v.hi = new Int16Array(v.w).fill(-1);     // opaque rows of each column
        for (let r = 0; r < v.h; ++r) for (let c = 0; c < v.w; ++c) if (v.px[r * v.w + c]) { if (v.lo[c] === v.h) v.lo[c] = r; v.hi[c] = r; }
        V.push(v);
    }
    // The offsets keep every sample off the pixel edges of all 8 pictures, where rounding could go either way.
    const unit = 84 / TILE_W[group], STEP = 0.5, OFF = 0.25, OFF_Y = 0.11;
    const R = Math.ceil(Math.max(...V.map(v => Math.max(v.ax, v.w - v.ax)))) + 2;
    const top = Math.ceil((Math.max(...V.map(v => v.ay)) + R * SE) / CE) + 2;     // a blade held out in front reaches highest
    const solid = (v, sx, sy) => {
        const c = Math.floor(sx), r = Math.floor(sy);
        return c >= 0 && c < v.w && r >= 0 && r < v.h && v.px[r * v.w + c] !== 0;
    };
    const col = new Int32Array(8), base = new Float64Array(8);
    const sweep = (step, dx, dy, out) => {
        const N = Math.round(2 * R / step) + 1, NZ = Math.round(top / step) + 1;
        let n = 0;
        for (let ix = 0; ix < N; ++ix) for (let iy = 0; iy < N; ++iy) {
            const X = ix * step - R + OFF, Y = iy * step - R + OFF_Y;
            let a = 0, b = NZ - 1;                              // heights every picture allows at all
            for (let k = 0; k < 8 && a <= b; ++k) {
                const v = V[k], c = Math.floor(X * v.rx + Y * v.ry + v.ax + dx);
                if (c < 0 || c >= v.w || v.hi[c] < 0) { b = -1; break; }
                col[k] = c; base[k] = (X * v.nx + Y * v.ny) * SE + v.ay + dy;
                a = Math.max(a, Math.floor(((base[k] - v.hi[c] - 1) / CE - OFF) / step));
                b = Math.min(b, Math.ceil(((base[k] - v.lo[c]) / CE - OFF) / step));
            }
            for (let iz = a; iz <= b; ++iz) {
                const z = (iz * step + OFF) * CE;
                let k = 0;
                for (; k < 8; ++k) { const r = Math.floor(base[k] - z), v = V[k]; if (r < 0 || r >= v.h || !v.px[r * v.w + col[k]]) break; }
                if (k === 8) { ++n; if (out) out.push((ix * N + iy) * NZ + iz); }
            }
        }
        return n;
    };
    // The artists' anchors are off by up to a pixel per unit: take the common shift that keeps most of the body.
    let best = -1, dx = 0, dy = 0;
    for (const x of [0, .5, 1, -.5]) for (const y of [0, -.5, .5]) {
        const n = sweep(1.5, x, y);
        if (n > best * 1.01) { best = n; dx = x; dy = y; }
    }
    const N = Math.round(2 * R / STEP) + 1, NZ = Math.round(top / STEP) + 1, occ = new Uint8Array(N * N * NZ), list = [];
    sweep(STEP, dx, dy, list);
    for (const c of list) occ[c] = 1;
    // Nearest body point of every pixel of every picture, kept up to date while points are added.
    const near = V.map(v => new Float64Array(v.w * v.h).fill(-1e9)), at = [0, 0, 0];
    const place = c => { const iz = c % NZ, r = (c - iz) / NZ, iy = r % N; at[0] = (r - iy) / N * STEP - R + OFF; at[1] = iy * STEP - R + OFF_Y; at[2] = iz * STEP + OFF; };
    const see = c => {
        place(c);
        for (let k = 0; k < 8; ++k) {
            const v = V[k], g = at[0] * v.nx + at[1] * v.ny, x = Math.floor(at[0] * v.rx + at[1] * v.ry + v.ax + dx), y = Math.floor(g * SE - at[2] * CE + v.ay + dy);
            if (x < 0 || y < 0 || x >= v.w || y >= v.h) continue;
            const d = g * CE + at[2] * SE, q = y * v.w + x;
            if (d > near[k][q]) near[k][q] = d;
        }
    };
    list.forEach(see);
    // A blade is thinner than the pictures' rounding, so the strict cut loses it. Put uncovered pixels back where most
    // other pictures (one pixel of slack) agree, growing from covered ones so that a blade stays in one piece.
    // The picture on screen (`all`) gets every one of its pixels.
    const own = V[ref];
    const refill = (k, all) => {
        const v = V[k], bare = [];
        for (let q = 0; q < v.w * v.h; ++q) if (v.px[q] && near[k][q] < -1e8) bare.push(q);
        const beside = (q, reach) => {              // depth of the closest covered pixel
            const c = q % v.w, r = (q - c) / v.w;
            let best = 1e9, d = NaN;
            for (let y = Math.max(0, r - reach); y <= Math.min(v.h - 1, r + reach); ++y) for (let x = Math.max(0, c - reach); x <= Math.min(v.w - 1, c + reach); ++x) {
                const p = y * v.w + x, l = (x - c) ** 2 + (y - r) ** 2;
                if (l < best && near[k][p] > -1e8) { best = l; d = near[k][p]; }
            }
            return d;
        };
        for (let reach = 1; bare.length && reach < 99;) {
            const before = bare.length;
            for (let t = bare.length - 1; t >= 0; --t) {
                const q = bare[t], d = beside(q, reach);
                if (isNaN(d)) continue;
                bare.splice(t, 1);
                const c = q % v.w, r = (q - c) / v.w, sx = c + .5 - v.ax - dx, sy = r + .5 - v.ay - dy, start = Math.max(SE * sy + CE * d, sy / SE + 1);
                let votes = 5.5, at0 = NaN;
                for (let g = .07 - R; g <= R; g += STEP) {      // along the line of sight, by its place over the ground (off the pixel edges)
                    const Z = (g * SE - sy) / CE;
                    if (Z < 0) continue;
                    const X = sx * v.rx + g * v.nx, Y = sx * v.ry + g * v.ny;
                    let n = 0;
                    for (let j = 0; j < 8; ++j) {
                        if (j === k) continue;
                        const o = V[j], px = X * o.rx + Y * o.ry + o.ax + dx, py = (X * o.nx + Y * o.ny) * SE - Z * CE + o.ay + dy;
                        if (solid(o, px, py)) n += 1.01;
                        else if (solid(o, px - 1, py) || solid(o, px + 1, py) || solid(o, px, py - 1) || solid(o, px, py + 1)) ++n;
                    }
                    if (n > votes + .5 || (n > votes - .5 && Math.abs(g - start) < Math.abs(at0 - start))) { votes = Math.max(votes, n); at0 = g; }
                }
                if (isNaN(at0)) { if (!all) continue; at0 = start; }
                const Z = (at0 * SE - sy) / CE, X = sx * v.rx + at0 * v.nx, Y = sx * v.ry + at0 * v.ny;
                for (let o = 0; o < 8; ++o) {
                    const ix = Math.floor((X + R - OFF) / STEP) + (o & 1), iy = Math.floor((Y + R - OFF_Y) / STEP) + (o >> 1 & 1), iz = Math.floor((Z - OFF) / STEP) + (o >> 2);
                    if (ix < 0 || iy < 0 || iz < 0 || ix >= N || iy >= N || iz >= NZ) continue;
                    const cell = (ix * N + iy) * NZ + iz;
                    if (occ[cell]) continue;
                    place(cell);
                    if (solid(own, at[0] * own.rx + at[1] * own.ry + own.ax + dx, (at[0] * own.nx + at[1] * own.ny) * SE - at[2] * CE + own.ay + dy)) { occ[cell] = 1; list.push(cell); see(cell); }
                }
            }
            if (bare.length === before) reach = all ? reach + 2 : 99;
        }
    };
    for (let k = 0; k < 8; ++k) if (k !== ref) refill(k, false);
    // Specks that hang in the air are rounding, not body.
    const stack = [], mark = new Uint8Array(occ.length), steps = ball26(N, NZ);
    for (const first of list) {
        if (mark[first]) continue;
        const piece = [first];
        mark[first] = 1; stack.push(first);
        while (stack.length) {
            const c = stack.pop();
            for (const s of steps) { const o = c + s; if (occ[o] && !mark[o]) { mark[o] = 1; stack.push(o); piece.push(o); } }
        }
        if (piece.length < 60) for (const c of piece) occ[c] = 0;
    }
    list.splice(0, list.length, ...list.filter(c => occ[c]));
    for (const n of near) n.fill(-1e9);
    list.forEach(see);
    refill(ref, true);
    // Keep what can ever be seen: the skin, whatever the picture on screen shows, and the inside (for the joints).
    const n = list.length, pos = new Float64Array(3 * n), rgb = new Uint32Array(n), skin = new Uint8Array(n), dense = new Float32Array(n), nor = new Float32Array(3 * n), lit = new Float32Array(n);
    const ball = [];
    for (let x = -5; x <= 5; x += 2) for (let y = -5; y <= 5; y += 2) for (let z = -5; z <= 5; z += 2) if (x * x + y * y + z * z <= 30) ball.push([x, y, z, (x * N + y) * NZ + z]);
    for (let j = 0; j < n; ++j) {
        const c = list[j], iz = c % NZ, q = (c - iz) / NZ, iy = q % N, ix = (q - iy) / N;
        place(c); pos.set(at, 3 * j);
        const X = at[0], Y = at[1], Z = at[2];
        const inner = ix > 5 && iy > 5 && iz > 5 && ix < N - 6 && iy < N - 6 && iz < NZ - 6;
        skin[j] = !(ix && iy && iz && ix < N - 1 && iy < N - 1 && iz < NZ - 1 && occ[c - N * NZ] && occ[c + N * NZ] && occ[c - NZ] && occ[c + NZ] && occ[c - 1] && occ[c + 1]);
        dense[j] = 1;
        let nx = 0, ny = 0, nz = 1;
        if (skin[j]) {          // which way the surface looks, and how much body surrounds the point (thin = weapon, feather)
            let a = 0, b = 0, e = 0, m = 0;
            for (const [x, y, z, o] of ball) if (inner ? occ[c + o] : ix + x >= 0 && iy + y >= 0 && iz + z >= 0 && ix + x < N && iy + y < N && iz + z < NZ && occ[c + o]) { ++m; a -= x; b -= y; e -= z; }
            const l = Math.hypot(a, b, e) || 1;
            nx = a / l; ny = b / l; nz = e / l; dense[j] = m / ball.length;
        }
        nor[3 * j] = nx; nor[3 * j + 1] = ny; nor[3 * j + 2] = nz;
        // Colour, and the light it was painted in: what the picture on screen shows it owns; the rest blends the pictures that see it best.
        let r = 0, g = 0, b = 0, w = 0, light = 0;
        for (let t = 0; t < 8; ++t) {
            const k = (ref + t) & 7, v = V[k], along = X * v.nx + Y * v.ny, x = Math.floor(X * v.rx + Y * v.ry + v.ax + dx), y = Math.floor(along * SE - Z * CE + v.ay + dy);
            if (x < 0 || y < 0 || x >= v.w || y >= v.h) continue;
            const pixel = v.px[y * v.w + x];
            if (!pixel || near[k][y * v.w + x] - along * CE - Z * SE > 1.1) continue;
            const side = nx * v.rx + ny * v.ry, front = nx * v.nx + ny * v.ny, f = t ? Math.max(0, front * CE + nz * SE) ** 6 : 1;
            r += f * (pixel & 255); g += f * (pixel >> 8 & 255); b += f * (pixel >> 16 & 255); light += f * shade(side, front, nz); w += f;
            if (!t) { skin[j] = 1; break; }
        }
        if (w > .002) { rgb[j] = (0xff000000 | Math.round(b / w) << 16 | Math.round(g / w) << 8 | Math.round(r / w)) >>> 0; lit[j] = light / w; }
    }
    // What no picture shows (the inside, armpits) takes the colour of the closest spot that one does show.
    if (grid.length < occ.length) grid = new Int32Array(occ.length);
    list.forEach((c, j) => { grid[c] = j + 1; });
    const wave = [];
    for (let j = 0; j < n; ++j) if (rgb[j]) wave.push(j);
    for (let h = 0; h < wave.length; ++h) for (const o of [1, -1, NZ, -NZ, N * NZ, -N * NZ]) {
        const j = grid[list[wave[h]] + o] - 1;
        if (j >= 0 && !rgb[j]) { rgb[j] = rgb[wave[h]]; lit[j] = lit[wave[h]]; wave.push(j); }
    }
    for (let j = 0; j < n; ++j) if (!rgb[j]) { rgb[j] = 0xff303030; lit[j] = AMBIENT; }
    for (let j = 0; j < 3 * n; ++j) pos[j] *= unit;
    const body = { kind, group, ref, n, pos, rgb, nor, lit, skin, dense, dx, dy };
    body.cells = list; body.steps = steps;
    // Is a point (px0) out of sight in the picture on screen?
    body.hidden = (X, Y, Z) => {
        const g = (X * own.nx + Y * own.ny) / unit, x = Math.floor((X * own.rx + Y * own.ry) / unit + own.ax + dx), y = Math.floor(g * SE - Z / unit * CE + own.ay + dy);
        return x >= 0 && y >= 0 && x < own.w && y < own.h && near[ref][y * own.w + x] - g * CE - Z / unit * SE > .8;
    };
    if (like) follow(body, like); else { body.rig = findRig(body); bind(body); }
    // The carved body is a little fatter than the artists' model: points outside the game's own shadow picture cast none.
    // Weapons are too thin for that test and always do.
    const dark = art.frame(kind, act, group, ref, i, 0, true);
    body.cast = Uint8Array.from(body.rgb, (_, j) => {
        const X = body.pos[3 * j] / unit, Y = body.pos[3 * j + 1] / unit, Z = body.pos[3 * j + 2] / unit;
        return body.part[j] === WEAPON || solid(dark, X * own.rx + Y * own.ry + SUN_X * Z + dark.ax + dx, (X * own.nx + Y * own.ny) * SE + SUN_Y * Z + dark.ay + dy) ? 1 : 0;
    });
    for (const c of list) grid[c] = 0;
    for (const k of ['skin', 'dense', 'hidden', 'cells', 'steps']) delete body[k];
    return body;
}

let grid = new Int32Array(0);            // cell -> point + 1, reused between bodies and always handed back empty
/** Steps to the 26 neighbours in a voxel grid. */
const ball26 = (N, NZ) => { const o = []; for (let x = -1; x <= 1; ++x) for (let y = -1; y <= 1; ++y) for (let z = -1; z <= 1; ++z) if (x || y || z) o.push((x * N + y) * NZ + z); return o; };
const median = a => a.length ? a.sort((x, y) => x - y)[a.length >> 1] : NaN;

// How far a weapon spreads around its axis (px0): shafts and blades, a bow, a crossbow. The gun crew has none.
const ARMED = { 700: 3, 701: 7, 702: 3, 703: 2.6, 704: 2.6, 708: 3, 709: 7 }, BLADE = { 700: 7.5, 702: 5 };

/** The longest straight thin thing in the body: {c, u, a, b, r}, the axis c + t * u for t = a .. b. */
function findWeapon(b, r) {
    const { pos, n, dense, skin } = b, thin = [], all = [], rnd = random(b.kind), wide = r > 5;
    for (let j = 0; j < n; ++j) if (skin[j]) {
        if (wide ? dense[j] < .25 : j % 2) all.push(j);
        if (dense[j] < (wide ? .25 : .42) && pos[3 * j + 2] > 5) thin.push(j);
    }
    /** How well the line c + t * u runs along something long, straight and thin, and from where to where. */
    const measure = (c, u) => {
        const on = new Uint16Array(200), round = new Uint16Array(200), slim = new Float32Array(200), near = wide ? 12 : 3;
        for (const j of all) {
            const x = pos[3 * j] - c[0], y = pos[3 * j + 1] - c[1], z = pos[3 * j + 2] - c[2], t = x * u[0] + y * u[1] + z * u[2], o = x * x + y * y + z * z - t * t;
            if (o < near) { const k = Math.floor(t) + 100; ++on[k]; slim[k] += Math.max(0, .42 - dense[j]); } else if (o > 16 && o < 42) ++round[Math.floor(t) + 100];
        }
        let score = 0, from = 0, to = 0, last = -99, start = 0, run = 0;
        for (let t = 0; t < 200; ++t) if (on[t] > 1 && (wide || round[t] <= on[t])) {
            if (t - last > 18) { start = t; run = 0; }
            last = t; run += slim[t] / on[t];
            if (run > score) { score = run; from = start; to = t; }
        }
        return { score, c, u, a: from - 100, b: to - 99, r };
    };
    let best = null;
    for (let it = 0; it < 260 && thin.length > 40; ++it) {
        const p = thin[Math.floor(rnd() * thin.length)], q = thin[Math.floor(rnd() * thin.length)];
        const c = [pos[3 * p], pos[3 * p + 1], pos[3 * p + 2]], d = [pos[3 * q] - c[0], pos[3 * q + 1] - c[1], pos[3 * q + 2] - c[2]], l = Math.hypot(...d);
        if (l < 14) continue;
        const line = measure(c, d.map(v => v / l));
        if (!best || line.score > best.score) best = line;
    }
    if (!best || best.score < 2.5) return null;
    // Two points only give a rough line: lay it through all thin points around it.
    for (let it = 0; it < 5 && !wide; ++it) {
        const { c, u } = best, o = [0, 0, 0], ot = [0, 0, 0];
        let w = 0, t1 = 0, t2 = 0;
        for (const j of thin) {
            const q = [pos[3 * j] - c[0], pos[3 * j + 1] - c[1], pos[3 * j + 2] - c[2]], t = dot(q, u), f = .45 - dense[j];
            if (t < best.a - 8 || t > best.b + 8 || dot(q, q) - t * t > 16) continue;
            w += f; t1 += f * t; t2 += f * t * t;
            for (let k = 0; k < 3; ++k) { const e = (q[k] - t * u[k]) * f; o[k] += e; ot[k] += e * t; }
        }
        const det = w * t2 - t1 * t1;
        if (det < 1e-3) break;
        const tilt = ot.map((v, k) => (w * v - t1 * o[k]) / det), line = measure(c.map((v, k) => v + (o[k] - tilt[k] * t1) / w), unitv(u.map((v, k) => v + tilt[k])));
        if (line.score < .8 * best.score) break;
        best = line;
    }
    best.at = t => best.c.map((v, k) => v + best.u[k] * t);
    if (BLADE[b.kind]) {            // the end with more thin points around it carries the blade
        const at = [0, 0];
        for (const j of thin) {
            const x = pos[3 * j] - best.c[0], y = pos[3 * j + 1] - best.c[1], z = pos[3 * j + 2] - best.c[2], t = x * best.u[0] + y * best.u[1] + z * best.u[2], o = Math.sqrt(Math.max(0, x * x + y * y + z * z - t * t));
            if (o > 2 && o < 8) { if (t > best.a - 3 && t < best.a + 14) ++at[0]; else if (t < best.b + 3 && t > best.b - 14) ++at[1]; }
        }
        best.blade = [at[0] > at[1] ? best.a - 3 : best.b - 14, at[0] > at[1] ? best.a + 14 : best.b + 3, BLADE[b.kind]];
    }
    return best;
}

/** Where the joints are in this frame: a standard soldier, pulled onto the carved body. px0, body axes. */
function findRig(b) {
    const H = 50, { pos, n, dense } = b;      // sole to crown without the hat
    const slice = (lo, hi, reach) => {        // middle of the solid part of the body between two heights
        const x = [], y = [];
        for (let j = 0; j < n; ++j) if (pos[3 * j + 2] >= lo * H && pos[3 * j + 2] < hi * H && dense[j] > .45 && Math.hypot(pos[3 * j], pos[3 * j + 1]) < reach) { x.push(pos[3 * j]); y.push(pos[3 * j + 1]); }
        return [median(x) || 0, median(y) || 0];
    };
    const hip = slice(.46, .56, 14), chest = slice(.66, .8, 14), head = slice(.86, 1, 16);
    // Feet: the two ends of the largest spread near the ground; left is the one on the body's left.
    const low = [];
    for (let j = 0; j < n; ++j) if (pos[3 * j + 2] < .1 * H) low.push(j);
    let A = [2, 4], B = [-2, -4];
    for (const start of [[[0, 6], [0, -6]], [[8, 0], [-8, 0]]]) {
        let [p, q] = start.map(s => [s[0] + hip[0], s[1] + hip[1]]);
        for (let it = 0; it < 8; ++it) {
            const s = [[0, 0, 0], [0, 0, 0]];
            for (const j of low) {
                const x = pos[3 * j], y = pos[3 * j + 1], t = (x - p[0]) ** 2 + (y - p[1]) ** 2 < (x - q[0]) ** 2 + (y - q[1]) ** 2 ? s[0] : s[1];
                t[0] += x; t[1] += y; ++t[2];
            }
            if (s[0][2]) p = [s[0][0] / s[0][2], s[0][1] / s[0][2]];
            if (s[1][2]) q = [s[1][0] / s[1][2], s[1][1] / s[1][2]];
        }
        if (Math.hypot(p[0] - q[0], p[1] - q[1]) > Math.hypot(A[0] - B[0], A[1] - B[1]) + .5) { A = p; B = q; }
    }
    if (A[1] < B[1]) [A, B] = [B, A];
    const J = [];
    J[P.head] = [head[0], head[1], .92 * H];
    J[P.neck] = [(chest[0] + head[0]) / 2, (chest[1] + head[1]) / 2, .83 * H];
    J[P.shL] = [chest[0], chest[1] + 5.5, .79 * H]; J[P.shR] = [chest[0], chest[1] - 5.5, .79 * H];
    J[P.hipL] = [hip[0], hip[1] + 3, .5 * H]; J[P.hipR] = [hip[0], hip[1] - 3, .5 * H];
    const knee = (h, f) => [(h[0] + f[0]) / 2 + 1.5, (h[1] + f[1]) / 2, .27 * H];
    J[P.ftL] = [A[0], A[1], 2.2]; J[P.ftR] = [B[0], B[1], 2.2];
    J[P.knL] = knee(J[P.hipL], A); J[P.knR] = knee(J[P.hipR], B);
    const w = ARMED[b.kind] && findWeapon(b, ARMED[b.kind]);
    // Arms: solid points that are neither torso, head nor leg.
    const gap = (x, y, z, p, q, flat) => {
        const d = [q[0] - p[0], q[1] - p[1], q[2] - p[2]], t = Math.min(1, Math.max(0, ((x - p[0]) * d[0] + (y - p[1]) * d[1] + (z - p[2]) * d[2]) / dot(d, d)));
        return Math.hypot((x - p[0] - t * d[0]) * flat, y - p[1] - t * d[1], z - p[2] - t * d[2]);
    };
    const seat = [hip[0], hip[1], .5 * H], arm = [], sides = [[1, P.shL, P.elL, P.haL], [-1, P.shR, P.elR, P.haR]];
    for (let j = 0; j < n; ++j) {
        const x = pos[3 * j], y = pos[3 * j + 1], z = pos[3 * j + 2];
        if (z < .4 * H || dense[j] < .3 || gap(x, y, z, seat, J[P.neck], 1.2) < 6.6 || gap(x, y, z, J[P.hipL], J[P.knL], 1) < 4.5 || gap(x, y, z, J[P.hipR], J[P.knR], 1) < 4.5) continue;
        if (z > .8 * H && Math.hypot(x - head[0], y - head[1]) < 8.5) continue;
        arm.push(j);
    }
    const reach = .43 * H, held = {};
    if (w) {
        // A hand is where flesh meets the weapon: the one or two best places along its axis within a shoulder's reach.
        const flesh = new Float64Array(220), slot = t => Math.round(t) + 110;
        for (const j of arm) {
            const q = [pos[3 * j] - w.c[0], pos[3 * j + 1] - w.c[1], pos[3 * j + 2] - w.c[2]], t = dot(q, w.u);
            if (t > w.a - 9 && t < w.b + 9 && dense[j] > .42 && dot(q, q) - t * t < 20) for (let k = -2; k <= 2; ++k) flesh[slot(t) + k] += 1 / 5;
        }
        const far = (sh, t) => Math.hypot(...sub(w.at(t), J[sh])), found = [];
        for (let k = 0; k < 2; ++k) {
            let top = 0, at = 0;
            for (let t = w.a - 9; t <= w.b + 9; ++t) if (flesh[slot(t)] > top && found.every(f => Math.abs(f - t) > 6) && Math.min(far(P.shL, t), far(P.shR, t)) < reach) { top = flesh[slot(t)]; at = t; }
            if (top > (k ? 14 : 8)) found.push(at);
        }
        const cost = (l, r) => (l === undefined ? 0 : far(P.shL, l)) + (r === undefined ? 0 : far(P.shR, r)), [f, g] = found;
        const [l, r] = cost(f, g) < cost(g, f) ? [f, g] : [g, f];
        if (l !== undefined && far(P.shL, l) < reach) held[P.haL] = l;
        if (r !== undefined && far(P.shR, r) < reach) held[P.haR] = r;
        for (const t of Object.values(held)) { w.a = Math.min(w.a, t - 1); w.b = Math.max(w.b, t + 1); }        // the hilt is part of the weapon
        J[P.wA] = w.at(w.a); J[P.wB] = w.at(w.b); b.weapon = w;
    }
    // A free hand: the farthest point of the arm on its side; held out in front it may cross the middle. What sticks out
    // behind the hip is a scabbard. None stands out = the arm hangs down.
    const free = ([side, sh], taken) => {
        let far = 9, tip = null;
        for (const j of arm) {
            const q = [pos[3 * j], pos[3 * j + 1], pos[3 * j + 2]], d = Math.hypot(...sub(q, J[sh])), front = q[0] - chest[0];
            if ((q[1] - chest[1]) * side < (front > 8 ? -5 : 0) || (front < -5 && q[2] < .6 * H) || d < far || d > reach) continue;
            if ((w && gap(...q, J[P.wA], J[P.wB], 1) < 4) || (taken && Math.hypot(...sub(q, taken)) < 8)) continue;
            far = d; tip = q;
        }
        return tip;
    };
    const tips = sides.map(s => held[s[3]] === undefined ? free(s) : w.at(held[s[3]]));
    if (tips[0] && tips[1] && Math.hypot(...sub(...tips)) < 8) {        // both found the same hand: it belongs to the closer shoulder
        const other = Math.hypot(...sub(tips[0], J[P.shL])) < Math.hypot(...sub(tips[1], J[P.shR])) ? 1 : 0;
        if (held[sides[other][3]] === undefined) tips[other] = free(sides[other], tips[1 - other]);
    }
    for (const [i, [side, sh, el, ha]] of sides.entries()) {
        const S = J[sh];
        J[ha] = tips[i] || [S[0] + 2, S[1] + side * 2, S[2] - .32 * H];
        // Elbow: around the line from shoulder to hand, where most flesh is; if in doubt low and outside.
        const d = sub(J[ha], S), l = Math.hypot(...d), sag = Math.sqrt(Math.max(1, 81 - l * l / 4)), u = unitv(d), v = unitv(cross(u, Math.abs(u[2]) > .8 ? [1, 0, 0] : [0, 0, 1])), k = cross(u, v);
        let best = -1;
        for (let i = 0; i < 12; ++i) {
            const c = Math.cos(i * Math.PI / 6) * sag, e = Math.sin(i * Math.PI / 6) * sag, q = S.map((p, a) => p + d[a] / 2 + v[a] * c + k[a] * e);
            let m = 6 - .5 * (q[2] - S[2]) + .5 * side * (q[1] - S[1]);
            for (const j of arm) if ((pos[3 * j] - q[0]) ** 2 + (pos[3 * j + 1] - q[1]) ** 2 + (pos[3 * j + 2] - q[2]) ** 2 < 9) m += .15;
            if (m > best) { best = m; J[el] = q; }
        }
    }
    return { J, H };
}

// Part -> its bone (joint a to joint b), thickness, and the part and joint it hangs on.
const BONES = [];
BONES[HEAD] = [P.neck, P.head, 5, CHEST]; BONES[CHEST] = [P.neck, -1, 6, HIPS]; BONES[HIPS] = [-1, -2, 5.5, CHEST];
BONES[ARM_L] = [P.shL, P.elL, 2.9, CHEST]; BONES[ARM_R] = [P.shR, P.elR, 2.9, CHEST];
BONES[FORE_L] = [P.elL, P.haL, 2.7, ARM_L]; BONES[FORE_R] = [P.elR, P.haR, 2.7, ARM_R];
BONES[THIGH_L] = [P.hipL, P.knL, 3.4, HIPS]; BONES[THIGH_R] = [P.hipR, P.knR, 3.4, HIPS];
BONES[SHIN_L] = [P.knL, P.ftL, 2.8, THIGH_L]; BONES[SHIN_R] = [P.knR, P.ftR, 2.8, THIGH_R];

/** Gives every point its part (nearest bone) and a soft share of the neighbouring part around a joint. */
function bind(b) {
    const { J } = b.rig, { n, pos, dense, weapon: w } = b, mid = (p, q) => p.map((v, a) => (v + q[a]) / 2);
    const sh = mid(J[P.shL], J[P.shR]), hip = mid(J[P.hipL], J[P.hipR]), waist = mid(sh, hip);
    const joint = i => i === -1 ? waist : i === -2 ? hip : J[i];
    const seg = (x, y, z, p, q, flat) => {          // `flat`: a torso is wider than deep
        const d = [q[0] - p[0], q[1] - p[1], q[2] - p[2]], l = d[0] * d[0] + d[1] * d[1] + d[2] * d[2] || 1;
        const t = Math.min(1, Math.max(0, ((x - p[0]) * d[0] + (y - p[1]) * d[1] + (z - p[2]) * d[2]) / l));
        return Math.hypot((x - p[0] - t * d[0]) * flat, y - p[1] - t * d[1], z - p[2] - t * d[2]);
    };
    const part = new Uint8Array(n), other = new Uint8Array(n), share = new Float32Array(n), slots = new Map();
    for (let j = 0; j < n; ++j) {
        const x = pos[3 * j], y = pos[3 * j + 1], z = pos[3 * j + 2];
        if (w) {
            const t = (x - w.c[0]) * w.u[0] + (y - w.c[1]) * w.u[1] + (z - w.c[2]) * w.u[2];
            const d = Math.hypot(x - w.c[0] - t * w.u[0], y - w.c[1] - t * w.u[1], z - w.c[2] - t * w.u[2]);
            const blade = w.blade && d >= w.r && t > w.blade[0] && t < w.blade[1];
            if (z > 6 && d < (blade ? w.blade[2] : w.r) && t > w.a - 3 && t < w.b + 3 && dense[j] < (w.r > 5 || blade ? .3 : .5)) {
                part[j] = other[j] = WEAPON;
                const s = Math.floor(t); if (!slots.has(s)) slots.set(s, []); slots.get(s).push(j);
                continue;
            }
        }
        let best = 1e9;
        let skull = z > .78 * b.rig.H && Math.hypot(x - J[P.head][0], y - J[P.head][1]) < 11;
        if (skull && Math.hypot(x - J[P.head][0], y - J[P.head][1]) > 5.5) {      // solid down to the shoulders: a quiver or a pack, not a hat
            let c = b.cells[j], h = z;
            while (h > .74 * b.rig.H && grid[c]) { --c; h -= .5; }
            skull = h > .74 * b.rig.H;
        }
        for (let p = skull ? HEAD : CHEST; p < WEAPON; ++p) {
            const [a, c, r] = BONES[p], d = seg(x, y, z, joint(a), joint(c), p === CHEST || p === HIPS ? 1.35 : 1) / r;
            if (d < best) { best = d; part[j] = p; }
        }
        other[j] = part[j];
        for (let p = 0; p < WEAPON; ++p) {        // joints next to this part: its own root and its children's
            const q = part[j], pivot = p === q ? joint(BONES[q][0]) : BONES[p][3] === q ? joint(BONES[p][0]) : null;
            if (!pivot) continue;
            const d = Math.hypot(x - pivot[0], y - pivot[1], z - pivot[2]), s = .5 * (1 - d / 5);
            if (s > share[j]) { share[j] = s; other[j] = p === q ? BONES[q][3] : p; }
        }
    }
    // What is joined to the body only through the weapon belongs to the weapon.
    if (w) {
        const seen = new Uint8Array(n), pieces = [];
        for (let j = 0; j < n; ++j) if (!seen[j] && part[j] !== WEAPON) {
            const piece = [j];
            seen[j] = 1;
            for (let h = 0; h < piece.length; ++h) for (const s of b.steps) { const o = grid[b.cells[piece[h]] + s] - 1; if (!(o >= 0)) continue; if (part[o] === WEAPON) piece.armed = true; else if (!seen[o]) { seen[o] = 1; piece.push(o); } }
            pieces.push(piece);
        }
        pieces.sort((p, q) => q.length - p.length);
        const body = new Set(pieces[0]);
        for (const piece of pieces.slice(1)) {
            let to = WEAPON, best = 1e9;
            if (!piece.armed) for (let j = 0; j < n; ++j) if (part[j] === WEAPON || (b.skin[j] && body.has(j))) {     // a loose speck goes with what is closest
                const d = (pos[3 * j] - pos[3 * piece[0]]) ** 2 + (pos[3 * j + 1] - pos[3 * piece[0] + 1]) ** 2 + (pos[3 * j + 2] - pos[3 * piece[0] + 2]) ** 2;
                if (d < best) { best = d; to = part[j]; }
            }
            for (const j of piece) { part[j] = other[j] = to; share[j] = 0; }
        }
    }
    // Only the skin is drawn, plus the inside next to the joints, where bending opens the body.
    const out = { pos: [], nor: [], lit: [], rgb: [], part: [], other: [], share: [] };
    const add = (x, y, z, j, p, o, s) => { out.pos.push(x, y, z); out.nor.push(b.nor[3 * j], b.nor[3 * j + 1], b.nor[3 * j + 2]); out.lit.push(b.lit[j]); out.rgb.push(b.rgb[j]); out.part.push(p); out.other.push(o); out.share.push(s); };
    for (let j = 0; j < n; ++j) if (b.skin[j] || share[j] > .05) add(pos[3 * j], pos[3 * j + 1], pos[3 * j + 2], j, part[j], other[j], share[j]);
    // Hands and body hide a piece of the weapon: continue it from the closest piece in sight.
    if (w) for (let s = Math.floor(w.a); s < w.b; ++s) {
        if ((slots.get(s) || []).length > 5) continue;
        for (let k = 1; k < 40; ++k) {
            const from = [s - k, s + k].find(t => (slots.get(t) || []).length > 5);
            if (from === undefined) continue;
            for (const j of slots.get(from)) {
                const [x, y, z] = w.u.map((v, a) => pos[3 * j + a] + v * (s - from));
                if (z > 0 && b.hidden(x, y, z)) add(x, y, z, j, WEAPON, WEAPON, 0);
            }
            break;
        }
    }
    keepPoints(b, out);
}

function keepPoints(b, out) {
    b.n = out.part.length; b.pos = Float64Array.from(out.pos); b.nor = Float32Array.from(out.nor); b.lit = Float32Array.from(out.lit); b.rgb = Uint32Array.from(out.rgb);
    b.part = Uint8Array.from(out.part); b.other = Uint8Array.from(out.other); b.share = Float32Array.from(out.share);
}

/** The other zoom groups take skeleton and parts from the group-0 body `like`: every point copies its closest one. */
function follow(b, like) {
    b.rig = like.rig; b.weapon = like.weapon;
    const G = 2, key = (x, y, z) => ((x + 64) * 128 + y + 64) * 128 + z, cells = new Map(), out = { pos: [], nor: [], lit: [], rgb: [], part: [], other: [], share: [] };
    for (let j = 0; j < like.n; j += 3) {
        const k = key(Math.floor(like.pos[3 * j] / G), Math.floor(like.pos[3 * j + 1] / G), Math.floor(like.pos[3 * j + 2] / G));
        if (!cells.has(k)) cells.set(k, []); cells.get(k).push(j);
    }
    for (let i = 0; i < b.n; ++i) {
        const x = b.pos[3 * i], y = b.pos[3 * i + 1], z = b.pos[3 * i + 2], X = Math.floor(x / G), Y = Math.floor(y / G), Z = Math.floor(z / G);
        let best = 1e9, q = -1;
        for (let r = 1; r < 6 && q < 0; ++r) for (let a = -r; a <= r; ++a) for (let c = -r; c <= r; ++c) for (let e = -r; e <= r; ++e) for (const j of cells.get(key(X + a, Y + c, Z + e)) || []) {
            const d = (like.pos[3 * j] - x) ** 2 + (like.pos[3 * j + 1] - y) ** 2 + (like.pos[3 * j + 2] - z) ** 2;
            if (d < best) { best = d; q = j; }
        }
        if (q < 0) q = 0;
        if (b.skin[i] || like.share[q] > .05) { out.pos.push(x, y, z); out.nor.push(b.nor[3 * i], b.nor[3 * i + 1], b.nor[3 * i + 2]); out.lit.push(b.lit[i]); out.rgb.push(b.rgb[i]); out.part.push(like.part[q]); out.other.push(like.other[q]); out.share.push(like.share[q]); }
    }
    keepPoints(b, out);
}

// ---------------------------------------------------------------- the physics

const GRAVITY = 430;                    // px0 / s2: the fall of the original death pictures
const STEPS = 480;                      // physics steps per second
const POSE_MS = 1000 / 120;             // poses are kept this often; pictures change at 30 Hz, slow motion may use them all
//                head neck shL shR hipL hipR elL elR haL haR knL knR ftL ftR wA wB
const RADIUS = [4.6, 3.6, 4, 4, 4.4, 4.4, 2.2, 2.2, 1.8, 1.8, 2.6, 2.6, 2.2, 2.2, .9, .9];
const WEIGHT = [1.1, .8, 1.2, 1.2, 1.5, 1.5, .45, .45, .35, .35, .8, .8, .55, .55, .3, .3];

/**
 * The three strengths. `throw` = how far the body ends from where it stood, in tiles; Ragdoll.aim() finds the push for it,
 * starting at `push` (px0 / s; a tile is 59 px0). `focus` = how much of the push lands around the wound instead of the
 * whole body, `tone` = seconds until the muscles have let go, `grip` = seconds until the hand has.
 */
const HITS = {
    melee: { throw: .45, push: 40, lift: 8, focus: .55, at: [.62, .8], turn: 1.2, flip: 0, tone: .3, grip: .35, bounce: .05 },
    ranged: { throw: .85, push: 88, lift: 58, focus: .5, at: [.6, .86], turn: 3, flip: .6, tone: .17, grip: .16, bounce: .12 },
    cannon: { throw: 2.9, push: 172, lift: 205, focus: .25, at: [.2, .6], turn: 4.5, flip: 6.5, tone: .07, grip: 0, bounce: .24 },
};

function random(seed) {                 // mulberry32
    let a = (seed * 2654435761) >>> 0;
    return () => { a = (a + 0x6d2b79f5) >>> 0; let t = Math.imul(a ^ a >>> 15, 1 | a); t = t + Math.imul(t ^ t >>> 7, 61 | t) ^ t; return ((t ^ t >>> 14) >>> 0) / 4294967296; };
}
const sub = (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]];
const dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
const cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
const unitv = a => { const l = Math.hypot(a[0], a[1], a[2]) || 1; return [a[0] / l, a[1] / l, a[2] / l]; };
const mul = (A, B) => { const o = new Array(9); for (let r = 0; r < 3; ++r) for (let c = 0; c < 3; ++c) o[3 * r + c] = A[3 * r] * B[c] + A[3 * r + 1] * B[3 + c] + A[3 * r + 2] * B[6 + c]; return o; };
const apply = (M, v) => [M[0] * v[0] + M[1] * v[1] + M[2] * v[2], M[3] * v[0] + M[4] * v[1] + M[5] * v[2], M[6] * v[0] + M[7] * v[1] + M[8] * v[2]];
/** Shortest rotation from unit vector a to b. */
function between(a, b) {
    const v = cross(a, b), k = 1 / Math.max(1 + dot(a, b), 1e-3), [x, y, z] = v;
    return [1 - k * (y * y + z * z), k * x * y - z, k * x * z + y, k * x * y + z, 1 - k * (x * x + z * z), k * y * z - x, k * x * z - y, k * y * z + x, 1 - k * (x * x + y * y)];
}
/** Axes of a body block: up along `u`, sideways towards `s`. */
function axes(u, s) {
    const a = unitv(u), f = unitv(cross(s, a)), l = cross(a, f);
    return [f[0], l[0], a[0], f[1], l[1], a[1], f[2], l[2], a[2]];
}
const transpose = m => [m[0], m[3], m[6], m[1], m[4], m[7], m[2], m[5], m[8]];

/** Something that falls: joints `p` with speeds `v` over `ground`. A pose is kept every POSE_MS until it lies still. */
class Fall {
    constructor(ground) { this.ground = ground; this.time = 0; this.done = false; this.quiet = 0; this.poses = []; }
    /** The ground stops the joints (each keeps `radius` above it); gives the new speeds after a step from `old`. */
    land(old, dt) {
        const { p, v, radius, bounce } = this;
        for (let i = 0; i < p.length; ++i) {
            const floor = this.ground(p[i][0] / TILE, p[i][1] / TILE) + radius[i];
            const deep = floor - p[i][2], hard = v[i][2];
            if (deep > 0) {
                p[i][2] = floor;
                const dx = p[i][0] - old[i][0], dy = p[i][1] - old[i][1], l = Math.hypot(dx, dy);
                const grip = l > 0 ? Math.min(1, .62 * deep / l + 1.2 * dt) : 0;         // Coulomb friction, a little drag in the grass
                p[i][0] -= dx * grip; p[i][1] -= dy * grip;
            }
            for (let k = 0; k < 3; ++k) v[i][k] = (p[i][k] - old[i][k]) / dt * (1 - .25 * dt);
            if (deep > 0 && hard < -60) v[i][2] = Math.max(v[i][2], -hard * bounce);
        }
    }
    /** Time goes on. At rest once nothing has moved a pixel for a while; a last tremble does not count. */
    tick(dt) {
        const { p } = this;
        this.time += dt;
        if (!this.still || p.some((q, i) => Math.hypot(...sub(q, this.still[i])) > .7)) { this.still = p.map(q => q.slice()); this.quiet = 0; } else this.quiet += dt;
        if (this.quiet > .15 || this.time > 4) this.done = true;
    }
    /** Advances to `ms` after the hit; new poses appear every POSE_MS until the body lies still. */
    run(ms) {
        while (!this.done && this.time * 1000 < ms - 1e-6) {
            this.step(1 / STEPS);
            if (this.done || this.time * 1000 >= this.poses.length * POSE_MS - 1e-6) this.pose();
        }
    }
    /**
     * What to show `ms` after the hit: the pose (a new picture every `every` poses, 4 = 30 Hz) and how far the body
     * has slid on since (px0), because places change with every frame.
     */
    shown(ms, every = 4) {
        this.run(ms + POSE_MS * every);
        const last = this.poses.length - 1, at = Math.min(last, ms / POSE_MS + 1e-6), i = Math.min(last, Math.floor(at / every) * every);
        const a = this.poses[Math.floor(at)], b = this.poses[Math.min(last, Math.floor(at) + 1)], u = at - Math.floor(at), from = this.poses[i];
        const index = at >= last ? last : i, pose = this.poses[index];
        return { index, pose, slide: a.root.map((v, k) => v + (b.root[k] - v) * u - (index === last ? this.poses[last].root[k] : from.root[k])) };
    }
    /** The ground point the picture of `pose` hangs on (world px0): where the soldier stood, moved along with the hips. */
    place(pose) {
        const x = this.at[0] + pose.root[0] - this.poses[0].root[0], y = this.at[1] + pose.root[1] - this.poses[0].root[1];
        return [x, y, this.ground(x / TILE, y / TILE)];
    }
}

class Ragdoll extends Fall {
    /**
     * `rig` of the carved body; the soldier stands at `x, y` (tiles) facing `dir16`. `hit` = key of HITS,
     * `dir` = direction of the blow over the ground (tile axes), `ground(x, y)` = height in px0.
     */
    constructor(rig, x, y, dir16, hit, dir, seed, ground, gain = 1) {
        super(ground || (() => 0));
        const a = dir16 * Math.PI / 8, c = Math.cos(a), s = Math.sin(a), h = HITS[hit], rnd = random(seed);
        this.at = [x * TILE, y * TILE, this.ground(x, y)];
        this.turnBody = [-c, -s, 0, s, -c, 0, 0, 0, 1];            // body axes -> world axes
        this.count = rig.J[P.wA] ? 16 : 14;
        this.rest = rig.J.map(j => apply(this.turnBody, j));
        this.p = this.rest.map(r => r.map((v, k) => v + this.at[k]));
        this.hit = h; this.bounce = h.bounce; this.radius = this.rest.map((r, i) => Math.min(RADIUS[i], r[2]));
        const vary = r => 1 + r * (2 * rnd() - 1), side = () => rnd() < .5 ? -1 : 1;
        const d = this.dir = unitv([dir[0], dir[1], 0]), push = h.push * gain * vary(.12), lift = h.lift * vary(.12);
        const wound = (h.at[0] + (h.at[1] - h.at[0]) * rnd()) * rig.H, turn = h.turn * side() * (.4 + .6 * rnd());
        this.wound = wound;
        const flip = h.flip * (rnd() < .6 ? 1 : -.8) * (.6 + .4 * rnd()), over = cross([0, 0, 1], d), mid = this.middle(this.rest);
        let share = 0, mass = 0;
        const near = this.rest.map((r, i) => { const w = Math.exp(-(((r[2] - wound) / 13) ** 2)); share += w * WEIGHT[i]; mass += WEIGHT[i]; return w; });
        this.v = this.rest.map((r, i) => {
            const f = push * (1 - h.focus + h.focus * near[i] * mass / share), q = sub(r, mid);
            const spin = cross([over[0] * flip, over[1] * flip, turn], q);
            return [d[0] * f + spin[0], d[1] * f + spin[1], lift + spin[2]];
        });
        const len = (i, j) => Math.hypot(...sub(this.rest[i], this.rest[j])), L = this.links = [];
        const rod = (i, j, k = 1) => L.push([i, j, len(i, j), len(i, j), k]);
        // The starting pose breaks no limit (that would push the body around). A limp body unfolds: `open` is where `lo` goes.
        const range = (i, j, lo, hi, k = .5, open = 0) => { const l = len(i, j), low = Math.min(lo, l); L.push([i, j, low, Math.max(hi, l), k, Math.max(0, open - low)]); };
        rod(P.head, P.neck); rod(P.neck, P.shL); rod(P.neck, P.shR); rod(P.shL, P.shR); rod(P.hipL, P.hipR);
        for (const [i, j] of [[P.shL, P.hipL], [P.shR, P.hipR], [P.shL, P.hipR], [P.shR, P.hipL], [P.neck, P.hipL], [P.neck, P.hipR]]) range(i, j, len(i, j) * .93, len(i, j) * 1.02, .8);
        for (const i of [P.shL, P.shR]) range(P.head, i, len(P.head, i) * .72, len(P.head, i) * 1.25);
        for (const i of [P.hipL, P.hipR]) range(P.head, i, len(P.head, i) * .86, 1e9);
        for (const [sh, el, ha] of [[P.shL, P.elL, P.haL], [P.shR, P.elR, P.haR]]) { rod(sh, el); rod(el, ha); { const arm = len(sh, el) + len(el, ha); range(sh, ha, 6, arm * .985, .5, arm * .8); } }
        for (const [hp, kn, ft, o] of [[P.hipL, P.knL, P.ftL, P.hipR], [P.hipR, P.knR, P.ftR, P.hipL]]) {
            rod(hp, kn); rod(kn, ft); { const leg = len(hp, kn) + len(kn, ft); range(hp, ft, 9, leg * .99, .5, leg * .9); } range(o, kn, 8, 1e9, .3); range(P.neck, kn, 13, 1e9, .5, 27);
        }
        range(P.knL, P.knR, 5, 21); range(P.ftL, P.ftR, 4.5, 38);
        if (this.count === 16) {
            rod(P.wA, P.wB);
            // The hand nearest to the weapon holds it until the grip opens.
            let best = 1e9;
            for (const ha of [P.haL, P.haR]) {
                const w = sub(this.rest[P.wB], this.rest[P.wA]), q = sub(this.rest[ha], this.rest[P.wA]), t = Math.min(1, Math.max(0, dot(q, w) / dot(w, w)));
                const gap = Math.hypot(...q.map((v, k) => v - t * w[k]));
                if (gap < best) { best = gap; this.grip = { ha, t, gap }; }
            }
        }
        this.weaponTurn = null;
        this.pose();
    }
    middle(p) { let m = 0; const c = [0, 0, 0]; for (let i = 0; i < 14; ++i) { m += WEIGHT[i]; for (let k = 0; k < 3; ++k) c[k] += p[i][k] * WEIGHT[i]; } return c.map(v => v / m); }
    /** Rotation that lays the starting pose best over the body now (polar decomposition, warm started). */
    stance(mid) {
        const m0 = this.restMid || (this.restMid = this.middle(this.rest)), A = new Array(9).fill(0);
        for (let i = 0; i < 14; ++i) { const p = sub(this.p[i], mid), q = sub(this.rest[i], m0); for (let r = 0; r < 3; ++r) for (let c = 0; c < 3; ++c) A[3 * r + c] += WEIGHT[i] * p[r] * q[c]; }
        let R = this.R || [1, 0, 0, 0, 1, 0, 0, 0, 1];
        for (let it = 0; it < 3; ++it) {
            const w = [0, 0, 0]; let den = 1e-9;
            for (let c = 0; c < 3; ++c) { const r = [R[c], R[3 + c], R[6 + c]], a = [A[c], A[3 + c], A[6 + c]], x = cross(r, a); w[0] += x[0]; w[1] += x[1]; w[2] += x[2]; den += dot(r, a); }
            const k = 1 / Math.abs(den), t = [w[0] * k, w[1] * k, w[2] * k], ang = Math.hypot(...t);
            if (ang < 1e-7) break;
            const [x, y, z] = t.map(v => v / ang), s = Math.sin(ang), c = Math.cos(ang), o = 1 - c;
            R = mul([c + x * x * o, x * y * o - z * s, x * z * o + y * s, x * y * o + z * s, c + y * y * o, y * z * o - x * s, x * z * o - y * s, y * z * o + x * s, c + z * z * o], R);
        }
        return this.R = R;
    }
    step(dt) {
        const { p, v, count, hit } = this, old = p.map(q => q.slice());
        for (let i = 0; i < count; ++i) { v[i][2] -= GRAVITY * dt; for (let k = 0; k < 3; ++k) p[i][k] += v[i][k] * dt; }
        // Muscles: the dying body holds its stance for a moment, then goes limp.
        const tone = 1 - Math.exp(-140 * Math.exp(-3 * this.time / hit.tone) * dt);
        if (tone > 1e-4) {
            const mid = this.middle(p), R = this.stance(mid);
            for (let i = 0; i < 14; ++i) { const t = apply(R, sub(this.rest[i], this.restMid)); for (let k = 0; k < 3; ++k) p[i][k] += tone * (mid[k] + t[k] - p[i][k]); }
        }
        const limp = Math.min(1, Math.max(0, (this.time - hit.tone) / .7));
        for (const [i, j, lo, hi, k, open] of this.links) {
            const d = sub(p[j], p[i]), l = Math.hypot(d[0], d[1], d[2]) || 1e-6, wide = lo + open * limp;
            const want = l < lo ? lo : l > hi ? hi : l < wide ? l + (wide - l) * .02 : l;
            if (want === l) continue;
            const wi = 1 / WEIGHT[i], wj = 1 / WEIGHT[j], f = k * (l - want) / l / (wi + wj);
            for (let a = 0; a < 3; ++a) { p[i][a] += d[a] * f * wi; p[j][a] -= d[a] * f * wj; }
        }
        // Knees bend forward only, thighs stop a little behind the back. Every push has its counter-push, or the body would walk.
        const low = p[P.hipL].map((q, a) => (q + p[P.hipR][a]) / 2), spine = sub(p[P.neck], low), front = unitv(cross(sub(p[P.hipL], p[P.hipR]), spine));
        for (const [n, [hp, kn, ft]] of [[P.hipL, P.knL, P.ftL], [P.hipR, P.knR, P.ftR]].entries()) {
            const bend = dot(sub(p[kn], p[hp].map((q, a) => (q + p[ft][a]) / 2)), front), back = dot(sub(p[kn], p[hp]), front);
            if (!this.legs) this.legs = [];
            const [least, last] = this.legs[n] || (this.legs[n] = [Math.min(0, bend), Math.min(-5, back)]);
            if (bend < least) { const f = (least - bend) * .25; for (let a = 0; a < 3; ++a) { p[kn][a] += front[a] * f; p[hp][a] -= front[a] * f * .35; p[ft][a] -= front[a] * f * .5; } }
            if (back < last) { const f = (last - back) * .25; for (let a = 0; a < 3; ++a) { p[kn][a] += front[a] * f; p[hp][a] -= front[a] * f * WEIGHT[kn] / WEIGHT[hp]; } }
        }
        // Arms stay outside the torso.
        const sl = dot(spine, spine), core = WEIGHT[P.neck] + WEIGHT[P.hipL] + WEIGHT[P.hipR];
        for (const i of [P.elL, P.elR, P.haL, P.haR]) {
            const q = sub(p[i], low), t = Math.min(1, Math.max(0, dot(q, spine) / sl)), d = q.map((w, a) => w - t * spine[a]), l = Math.hypot(...d);
            if (l < 5.5 && l > 1e-3) for (let a = 0; a < 3; ++a) { const f = d[a] / l * (5.5 - l) * .1; p[i][a] += f; for (const c of [P.neck, P.hipL, P.hipR]) p[c][a] -= f * WEIGHT[i] / core; }
        }
        if (this.grip && this.time < hit.grip) {
            const { ha, t, gap } = this.grip, g = p[P.wA].map((q, a) => q + (p[P.wB][a] - q) * t), d = sub(g, p[ha]), l = Math.hypot(...d) || 1, m = WEIGHT[P.wA];
            const f = Math.max(0, l - gap) / l / (((1 - t) ** 2 + t * t) / m + 1 / WEIGHT[ha]);
            for (let a = 0; a < 3; ++a) { p[P.wA][a] -= d[a] * f * (1 - t) / m; p[P.wB][a] -= d[a] * f * t / m; p[ha][a] += d[a] * f / WEIGHT[ha]; }
        }
        this.land(old, dt);
        // Flesh damps the shaking of the limbs against each other, not the flight.
        const damp = Math.min(1, (2.2 + 5 * Math.min(1, this.time / 1.2)) * dt), vm = this.middle(v), pm = this.middle(p), I = [0, 0, 0, 0, 0, 0], Lm = [0, 0, 0];
        for (let i = 0; i < 14; ++i) { const r = sub(p[i], pm), l = cross(r, v[i]), m = WEIGHT[i]; for (let k = 0; k < 3; ++k) Lm[k] += m * l[k]; I[0] += m * (r[1] * r[1] + r[2] * r[2]); I[1] -= m * r[0] * r[1]; I[2] -= m * r[0] * r[2]; I[3] += m * (r[0] * r[0] + r[2] * r[2]); I[4] -= m * r[1] * r[2]; I[5] += m * (r[0] * r[0] + r[1] * r[1]); }
        const [xx, xy, xz, yy, yz, zz] = I, c0 = yy * zz - yz * yz, c1 = xz * yz - xy * zz, c2 = xy * yz - xz * yy, det = xx * c0 + xy * c1 + xz * c2;
        if (det > 1e-3) {
            const w = [(c0 * Lm[0] + c1 * Lm[1] + c2 * Lm[2]) / det, (c1 * Lm[0] + (xx * zz - xz * xz) * Lm[1] + (xy * xz - xx * yz) * Lm[2]) / det, (c2 * Lm[0] + (xy * xz - xx * yz) * Lm[1] + (xx * yy - xy * xy) * Lm[2]) / det];
            for (let i = 0; i < 14; ++i) { const r = cross(w, sub(p[i], pm)); for (let k = 0; k < 3; ++k) v[i][k] += damp * (vm[k] + r[k] - v[i][k]); }
        }
        this.tick(dt);
    }
    /** Turns of all parts for the present positions, kept as one pose of the fall. */
    pose() {
        const { p, rest } = this, mid = (a, b) => a.map((v, k) => (v + b[k]) / 2), M = [], O = [], Q = [];
        const block = q => { const sh = mid(q[P.shL], q[P.shR]), hp = mid(q[P.hipL], q[P.hipR]), u = sub(sh, hp); return [axes(u, sub(q[P.shL], q[P.shR])), axes(u, sub(q[P.hipL], q[P.hipR])), mid(sh, hp), hp]; };
        const now = block(p), was = this.was || (this.was = block(rest));
        const set = (part, turn, from, to) => { M[part] = turn; O[part] = from; Q[part] = to; };
        set(CHEST, mul(now[0], transpose(was[0])), rest[P.neck], p[P.neck]);
        set(HIPS, mul(now[1], transpose(was[1])), was[3], now[3]);
        const limb = (part, parent, a, b) => {
            const d = unitv(apply(M[parent], sub(rest[b], rest[a]))), e = unitv(sub(p[b], p[a]));
            set(part, mul(between(d, e), M[parent]), rest[a], p[a]);
        };
        limb(HEAD, CHEST, P.neck, P.head);
        limb(ARM_L, CHEST, P.shL, P.elL); limb(ARM_R, CHEST, P.shR, P.elR); limb(FORE_L, ARM_L, P.elL, P.haL); limb(FORE_R, ARM_R, P.elR, P.haR);
        limb(THIGH_L, HIPS, P.hipL, P.knL); limb(THIGH_R, HIPS, P.hipR, P.knR); limb(SHIN_L, THIGH_L, P.knL, P.ftL); limb(SHIN_R, THIGH_R, P.knR, P.ftR);
        if (this.count === 16) {
            const e = unitv(sub(p[P.wB], p[P.wA])), last = this.weaponTurn || { d: unitv(sub(rest[P.wB], rest[P.wA])), R: [1, 0, 0, 0, 1, 0, 0, 0, 1] };
            this.weaponTurn = { d: e, R: mul(between(last.d, e), last.R) };
            set(WEAPON, this.weaponTurn.R, rest[P.wA], p[P.wA]);
        }
        // Body axes -> world, as M * (point - O) + Q.
        const m = new Float64Array(12 * 12), root = now[3];
        for (let b = 0; b < 12; ++b) {
            if (!M[b]) continue;
            const T = mul(M[b], this.turnBody), o = apply(M[b], O[b]);
            m.set(T, 12 * b);
            for (let k = 0; k < 3; ++k) m[12 * b + 9 + k] = Q[b][k] - o[k];
        }
        this.poses.push({ m, root: root.slice(), t: this.time, joints: p.slice(0, this.count).map(q => q.slice()) });
    }
    /** How far the hips have travelled over the ground along the blow, in tiles. */
    thrown() { return dot(sub(this.poses[this.poses.length - 1].root, this.poses[0].root), this.dir) / TILE; }
    /**
     * The fall to show: run ahead of time (it takes a few ms), measured, and the push corrected until the throw is right
     * for its class. So a lunging soldier who would topple into the blow still falls away from it, and the order
     * melee < ranged < cannon always holds.
     */
    static aim(rig, x, y, dir16, hit, dir, seed, ground) {
        const want = HITS[hit].throw * (1 + .15 * (2 * random(seed + 77)() - 1));
        let best = null, miss = 1e9, gain = 1, slope = HITS[hit].throw;
        for (let i = 0, last = null; i < 6 && miss > .1 * want; ++i) {
            const fall = new Ragdoll(rig, x, y, dir16, hit, dir, seed, ground, gain);
            fall.run(1e9);
            const got = fall.thrown(), off = Math.abs(got - want);
            if (last && Math.abs(gain - last[0]) > .01) slope = Math.max(.3 * HITS[hit].throw, Math.min(2.5 * HITS[hit].throw, (got - last[1]) / (gain - last[0])));
            last = [gain, got];
            if (off < miss) { miss = off; best = fall; }
            gain = Math.max(.1, Math.min(4, gain + (want - got) / slope));
        }
        return best;
    }
}

// ---------------------------------------------------------------- the camera

/** World (tile axes, px0) -> view turned by `rot` quarter turns, as app::world_to_view_pt around the origin. */
const turnView = (x, y, rot) => rot === 1 ? [y, -x] : rot === 2 ? [-x, -y] : rot === 3 ? [-y, x] : [x, y];

/**
 * Photographs `body` in `pose` with the game's camera: {body, shadow}, each {w, h, ax, ay, px} like a game
 * picture, anchored at the ground point `origin` (world px0).
 */
function draw(body, pose, origin, rot) {
    const s = TILE_W[body.group] / 84, { n, pos, nor, lit, part, other, share, rgb } = body, m = pose.m, glow = new Float32Array(n);
    const sx = new Float64Array(n), sy = new Float64Array(n), sd = new Float64Array(n), hx = new Float64Array(n), hy = new Float64Array(n);
    let x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9, u0 = 1e9, v0 = 1e9, u1 = -1e9, v1 = -1e9;
    const [ax, ay] = turnView(1, 0, rot), [bx, by] = turnView(0, 1, rot);
    for (let j = 0; j < n; ++j) {
        const X = pos[3 * j], Y = pos[3 * j + 1], Z = pos[3 * j + 2], b = 12 * part[j], c = 12 * other[j], w = share[j], v = 1 - w;
        const wx = v * (m[b] * X + m[b + 1] * Y + m[b + 2] * Z + m[b + 9]) + (w && w * (m[c] * X + m[c + 1] * Y + m[c + 2] * Z + m[c + 9])) - origin[0];
        const wy = v * (m[b + 3] * X + m[b + 4] * Y + m[b + 5] * Z + m[b + 10]) + (w && w * (m[c + 3] * X + m[c + 4] * Y + m[c + 5] * Z + m[c + 10])) - origin[1];
        const wz = v * (m[b + 6] * X + m[b + 7] * Y + m[b + 8] * Z + m[b + 11]) + (w && w * (m[c + 6] * X + m[c + 7] * Y + m[c + 8] * Z + m[c + 11])) - origin[2];
        const gx = (wx * ax + wy * bx) * HALF, gy = (wx * ay + wy * by) * HALF, right = (gy - gx) * s, near = (gx + gy) * s, z = Math.max(wz, 0) * s;
        const nx = m[b] * nor[3 * j] + m[b + 1] * nor[3 * j + 1] + m[b + 2] * nor[3 * j + 2], ny = m[b + 3] * nor[3 * j] + m[b + 4] * nor[3 * j + 1] + m[b + 5] * nor[3 * j + 2];
        const ga = (nx * ax + ny * bx) * HALF, gb = (nx * ay + ny * by) * HALF;
        glow[j] = shade(gb - ga, ga + gb, m[b + 6] * nor[3 * j] + m[b + 7] * nor[3 * j + 1] + m[b + 8] * nor[3 * j + 2]) / lit[j];
        sx[j] = right; sy[j] = near * SE - z * CE; sd[j] = near * CE + z * SE;
        hx[j] = right + SUN_X * z; hy[j] = near * SE + SUN_Y * z;
        if (sx[j] < x0) x0 = sx[j]; if (sx[j] > x1) x1 = sx[j]; if (sy[j] < y0) y0 = sy[j]; if (sy[j] > y1) y1 = sy[j];
        if (hx[j] < u0) u0 = hx[j]; if (hx[j] > u1) u1 = hx[j]; if (hy[j] < v0) v0 = hy[j]; if (hy[j] > v1) v1 = hy[j];
    }
    // The body's own pictures were cut with a shift of the anchor: put it back.
    const ox = Math.ceil(-x0) + 2, oy = Math.ceil(-y0) + 2, w = Math.floor(x1) + ox + 3, h = Math.floor(y1) + oy + 3;
    const fx = ox + body.dx, fy = oy + body.dy, near = new Float64Array(w * h).fill(-1e9);
    for (let j = 0; j < n; ++j) { const q = Math.floor(sy[j] + fy) * w + Math.floor(sx[j] + fx); if (sd[j] > near[q]) near[q] = sd[j]; }
    const sum = new Float64Array(4 * w * h), px = new Uint32Array(w * h);
    for (let j = 0; j < n; ++j) {          // the front layer of a pixel, averaged: no flicker while the body turns
        const q = Math.floor(sy[j] + fy) * w + Math.floor(sx[j] + fx);
        if (sd[j] < near[q] - .75) continue;
        const c = rgb[j], f = glow[j]; sum[4 * q] += f * (c & 255); sum[4 * q + 1] += f * (c >> 8 & 255); sum[4 * q + 2] += f * (c >> 16 & 255); ++sum[4 * q + 3];
    }
    for (let q = 0; q < w * h; ++q) { const k = sum[4 * q + 3]; if (k) px[q] = (0xff000000 | Math.min(255, Math.round(sum[4 * q + 2] / k)) << 16 | Math.min(255, Math.round(sum[4 * q + 1] / k)) << 8 | Math.min(255, Math.round(sum[4 * q] / k))) >>> 0; }
    const tx = Math.ceil(-u0) + 2, ty = Math.ceil(-v0) + 2, tw = Math.floor(u1) + tx + 3, th = Math.floor(v1) + ty + 3, dark = new Uint32Array(tw * th);
    for (let j = 0; j < n; ++j) if (body.cast[j]) dark[Math.floor(hy[j] + ty + body.dy) * tw + Math.floor(hx[j] + tx + body.dx)] = 0xff000000;
    return { body: { w, h, ax: ox, ay: oy, px }, shadow: { w: tw, h: th, ax: tx, ay: ty, px: dark } };
}

/**
 * The pictures of a fall at pose `index`, like draw(), anchored at the soldier's ground point carried along with the
 * hips (Ragdoll.place). The first shadow is the game's own picture `first`.
 */
function photo(body, fall, index, rot, first) {
    const pose = fall.poses[index], out = draw(body, pose, fall.place(pose), rot);
    if (!index) out.shadow = first;
    return out;
}

const api = {
    UP: CE, TILE, TILE_W, SHADOW, POSE_MS, HITS, P, Art, Fall, Ragdoll, carve, shade, draw, photo, turnView, random,
    PART: { HEAD, CHEST, HIPS, ARM_L, ARM_R, FORE_L, FORE_R, THIGH_L, THIGH_R, SHIN_L, SHIN_R, WEAPON }, GRAVITY, STEPS, RADIUS, AMBIENT,
    vec: { sub, dot, cross, unitv, mul, apply, between, transpose },
};
if (typeof module !== 'undefined' && module.exports) module.exports = api; else root.RagdollKit = api;
})(typeof globalThis !== 'undefined' ? globalThis : this);
