// Ships for the ragdoll engine (showcase). Every pixel of a ship picture carries its distance from the camera, so the 16
// pictures together are a true model of the ship: Model reads it, Ship takes the damage, wreck() breaks it into bodies
// that fly, float, flood and sink.
//
// Units and axes are those of tools/ragdoll_showcase/ragdoll.js: px0, X forward, Y left, Z up from the anchor. The sea lies
// at the `level` where the drawn hull ends, a little below the anchor and different for each kind of ship.
'use strict';
const K = require('../ragdoll_showcase/ragdoll.js');
const { TILE_W, GRAVITY, random, shade } = K, { sub, dot, cross, unitv, mul, apply, transpose } = K.vec;
const SE = .5, CE = K.UP, HALF = Math.SQRT1_2;
const DEPTH = 2.2, DEPTH0 = .5;             // px0 per step of the depth byte, and where a step's middle is; fitted by reprojection
const AXIS = { 1501: 1.1, 1503: -1, 1504: 2.25 };       // px0 the turning axis lies right of the anchor (fitted; else 0)
const CELL = 3;                             // px0: grid of the hull's inside
/** Where the cannons look out: X, Y, Z of the muzzles, the same on both sides. The trading ships carry none. Read off the pictures. */
const GUNS = {
    1501: [[-67, 39, 27], [-45, 41, 27], [-22, 41, 27], [0, 41, 27], [22, 41, 27], [44, 39, 27], [66, 35, 27], [-55, 41, 12], [-33, 41, 12], [-11, 42, 11], [11, 42, 11], [34, 42, 11], [55, 39, 11]],
    1504: [[-25, 32, 29], [-6, 31, 29], [14, 31, 29]],
    1506: [[-80, 27, 38], [-67, 32, 35], [20, 40, 27], [36, 34, 29], [53, 28, 30], [25, 34, 48], [41, 30, 49]],
    1507: [[-79, 30, 28], [-62, 34, 26], [-44, 36, 24], [-25, 36, 22], [-7, 35, 21], [13, 36, 21], [31, 35, 22], [51, 28, 26], [-77, 30, 52], [-60, 33, 47], [80, 25, 73]],
    1508: [[41, 25, 58]],
};
const clamp = (v, lo, hi) => v < lo ? lo : v > hi ? hi : v, smooth = (a, b, v) => { const t = clamp((v - a) / (b - a), 0, 1); return t * t * (3 - 2 * t); };
const pack = (r, g, b) => (0xff000000 | clamp(Math.round(b), 0, 255) << 16 | clamp(Math.round(g), 0, 255) << 8 | clamp(Math.round(r), 0, 255)) >>> 0;
const hash = (a, b = 0, c = 0) => { let h = Math.imul(a | 0, 374761393) + Math.imul(b | 0, 668265263) + Math.imul(c | 0, 2147483647 - 5) | 0; h = Math.imul(h ^ h >>> 13, 1274126177); return ((h ^ h >>> 16) >>> 0) / 4294967296; };
/** The turn by the vector `w` (radians). */
function turn(w) {
    const l = Math.hypot(...w); if (l < 1e-9) return [1, 0, 0, 0, 1, 0, 0, 0, 1];
    const [x, y, z] = w.map(v => v / l), s = Math.sin(l), c = Math.cos(l), o = 1 - c;
    return [c + x * x * o, x * y * o - z * s, x * z * o + y * s, x * y * o + z * s, c + y * y * o, y * z * o - x * s, x * z * o - y * s, y * z * o + x * s, c + z * z * o];
}
const square = R => { const a = unitv([R[0], R[3], R[6]]), b0 = [R[1], R[4], R[7]], d = dot(a, b0), b = unitv(b0.map((v, k) => v - d * a[k])), c = cross(a, b); return [a[0], b[0], c[0], a[1], b[1], c[1], a[2], b[2], c[2]]; };
/** Body axes to world axes for a ship that looks in `dir16` (fractions allowed). */
const heading = dir => { const a = dir * Math.PI / 8, c = Math.cos(a), s = Math.sin(a); return [-c, -s, 0, s, -c, 0, 0, 0, 1]; };
/** Screen right and towards the viewer over the ground, per body X and Y, in picture `k` of 16. */
function pictureAxes(k) { const a = k * Math.PI / 8, c = Math.cos(a), s = Math.sin(a); return { rx: (s + c) * HALF, ry: (s - c) * HALF, nx: (s - c) * HALF, ny: -(s + c) * HALF }; }

// ---------------------------------------------------------------- the pictures as a model

/** How far each pixel of a picture is from the anchor towards the viewer, px0; NaN = clear. Freed of the byte's steps. */
function depthOf(art, kind, act, group, k) {
    const s = art.kinds[kind].sets[act], [w, h, , , off, len, fmt] = s.frames[group][k * s.fpf], d = art.bytes, raw = new Float32Array(w * h).fill(NaN), out = new Float32Array(w * h).fill(NaN);
    if (fmt !== 'BSH_RGBZ') throw new Error(`ship ${kind} has no depth: ${fmt}`);
    for (let p = off, x = 0, y = 0; p < off + len;) {
        const b = d[p++];
        if (b >= 0xfe) { ++y; x = 0; continue; }
        x += b;
        for (let n = d[p++]; n; --n, ++x, p += 2) raw[y * w + x] = -((d[p] << 24 >> 24) + DEPTH0) * DEPTH;
    }
    for (let y = 0; y < h; ++y) for (let x = 0; x < w; ++x) {
        const m = raw[y * w + x]; if (m !== m) continue;
        let t = 0, n = 0;
        for (let j = Math.max(0, y - 2); j <= Math.min(h - 1, y + 2); ++j) for (let i = Math.max(0, x - 2); i <= Math.min(w - 1, x + 2); ++i) { const v = raw[j * w + i]; if (Math.abs(v - m) < 4.6) { t += v; ++n; } }
        out[y * w + x] = t / n;
    }
    return out;
}

/** All pixels of the 16 pictures of one act as coloured spots; those of picture k are from[k] .. from[k + 1]. */
function spotsOf(art, kind, act, group, colour) {
    const unit = 84 / TILE_W[group], ox = (AXIS[kind] || 0) / unit, ims = [], from = [0], depth = [];
    for (let k = 0; k < 16; ++k) { const im = art.frame(kind, act, group, k, 0, colour); ims.push(im); depth.push(depthOf(art, kind, act, group, k)); from.push(from[k] + im.px.reduce((n, v) => n + (v ? 1 : 0), 0)); }
    const n = from[16], pos = new Float32Array(3 * n), nor = new Float32Array(3 * n), lit = new Float32Array(n), rgb = new Uint32Array(n);
    let j = 0;
    for (let k = 0; k < 16; ++k) {
        const { w, h, ax, ay, px } = ims[k], z = depth[k], a = pictureAxes(k), at = (x, y, o) => { if (x < 0 || y < 0 || x >= w || y >= h) return NaN; const v = z[y * w + x]; return Math.abs(v - o) < 7 ? v : NaN; };
        for (let y = 0; y < h; ++y) for (let x = 0; x < w; ++x) {
            const c = px[y * w + x]; if (!c) continue;
            const d = z[y * w + x], r = (x + .5 - ax - ox) * unit, s = (y + .5 - ay) * unit, near = SE * s + CE * d;
            const slope = (p, q) => (p === p && q === q ? (q - p) / 2 : p === p ? d - p : q === q ? q - d : 0) / unit;
            const gr = slope(at(x - 2, y, d), at(x + 2, y, d)) / 2, gs = slope(at(x, y - 2, d), at(x, y + 2, d)) / 2, l = Math.hypot(gr, gs, 1);
            const nr = -gr / l, nn = (-gs * SE + CE) / l, nu = (gs * CE + SE) / l;
            pos[3 * j] = r * a.rx + near * a.nx; pos[3 * j + 1] = r * a.ry + near * a.ny; pos[3 * j + 2] = SE * d - CE * s;
            nor[3 * j] = nr * a.rx + nn * a.nx; nor[3 * j + 1] = nr * a.ry + nn * a.ny; nor[3 * j + 2] = nu;
            lit[j] = shade(nr, nn, nu); rgb[j++] = c;
        }
    }
    return { n, pos, nor, lit, rgb, from, ims, depth, unit, ox };
}

class Model {
    constructor(art, kind, colour) {
        this.art = art; this.kind = kind; this.colour = colour; this.sets = new Map();
        const base = this.spots(0, 0);
        // The inside: cells no picture looks into.
        const R = Math.ceil(Math.max(...base.ims.map(i => Math.max(i.ax, i.w - i.ax))) / CELL), RY = Math.ceil(70 / CELL), RZ = 50, Z0 = -6, NX = 2 * R + 1, NY = 2 * RY + 1;
        const solid = new Uint8Array(NX * NY * RZ), axes = Array.from({ length: 16 }, (_, k) => pictureAxes(k));
        for (let ix = 0; ix < NX; ++ix) for (let iy = 0; iy < NY; ++iy) for (let iz = 0; iz < RZ; ++iz) {
            const X = (ix - R) * CELL, Y = (iy - RY) * CELL, Z = (iz + Z0) * CELL;
            let k = 0;
            for (; k < 16; ++k) {
                const a = axes[k], im = base.ims[k], r = X * a.rx + Y * a.ry, near = X * a.nx + Y * a.ny, x = Math.floor(r + im.ax + base.ox), y = Math.floor(near * SE - Z * CE + im.ay);
                if (x < 0 || y < 0 || x >= im.w || y >= im.h || !(base.depth[k][y * im.w + x] > near * CE + Z * SE + 1)) break;
            }
            if (k === 16) solid[(ix * NY + iy) * RZ + iz] = 1;
        }
        this.solid = (X, Y, Z) => { const ix = Math.round(X / CELL) + R, iy = Math.round(Y / CELL) + RY, iz = Math.round(Z / CELL) - Z0; return ix >= 0 && iy >= 0 && iz >= 0 && ix < NX && iy < NY && iz < RZ && solid[(ix * NY + iy) * RZ + iz] === 1; };
        // Per slice across the ship: how high and how low the hull reaches, and how wide it is at the bottom.
        this.slices = [];
        for (let ix = 0; ix < NX; ++ix) {
            let lo = 0, hi = -1, left = 0, right = 0;
            for (let iz = 0; iz < RZ; ++iz) {
                let a = -1, b = -1, m = 0;
                for (let iy = 0; iy < NY; ++iy) if (solid[(ix * NY + iy) * RZ + iz]) { if (a < 0) a = iy; b = iy; ++m; }
                if (m < 4) continue;
                if (hi < 0) { lo = iz; left = a; right = b; }
                hi = iz;
            }
            this.slices.push(hi < 0 ? null : { X: (ix - R) * CELL, lo: (lo + Z0) * CELL, hi: (hi + Z0) * CELL, a: (left - RY) * CELL, b: (right - RY) * CELL });
        }
        const hull = this.slices.filter(Boolean);
        this.aft = hull[0].X; this.fore = hull[hull.length - 1].X; this.hull = hull;
        this.slice = X => { let best = hull[0]; for (const s of hull) if (Math.abs(s.X - X) < Math.abs(best.X - X)) best = s; return best; };
        this.level = hull.map(s => s.lo).sort((a, b) => a - b)[hull.length >> 1] + 2;
        this.beam = Math.max(...hull.map(s => s.b - s.a));
        this.inHull = (X, Y, Z) => {                // part of the hull or on it, not of the rigging
            if (X < this.aft - 14 || Z < this.slice(X).hi || (X > this.fore - 25 && Z < this.slice(X).hi + 22 + .5 * (X - this.fore))) return true;      // stern, sides, bowsprit
            for (const [a, b, c] of [[0, 0, 0], [0, 0, -9], [0, 6, -4], [0, -6, -4], [6, 0, -4], [-6, 0, -4]]) if (this.solid(X + a, Y + b, Z + c)) return true;
            return false;
        };
        // Masts: upright, thin and in the middle.
        const seen = new Map();
        for (let j = 0; j < base.n; ++j) if (Math.abs(base.pos[3 * j + 1]) < 4) { const x = Math.round(base.pos[3 * j] / 3), z = Math.round(base.pos[3 * j + 2] / 3); if (!seen.has(x)) seen.set(x, new Set()); seen.get(x).add(z); }
        const found = [];
        for (const [x, zs] of seen) {
            if (3 * x < this.aft || 3 * x > this.fore) continue;
            const foot = Math.round(this.slice(3 * x).hi / 3) + 3; let top = foot, miss = 0, n = 0;
            for (let z = foot; miss < 6; ++z) if (zs.has(z)) { top = z; miss = 0; ++n; } else ++miss;
            if (top - foot > 22) found.push({ X: 3 * x, foot: 3 * foot - 9, top: 3 * top, n });
        }
        found.sort((a, b) => b.n - a.n);
        this.masts = [];
        for (const m of found) if (this.masts.length < 3 && this.masts.every(o => Math.abs(o.X - m.X) > 28)) this.masts.push(m);
        this.masts.sort((a, b) => a.X - b.X);
        this.pole = (X, Y, Z) => this.masts.some(m => Math.abs(X - m.X) < 6 && Math.abs(Y) < 6 && Z > m.foot);
        this.guns = (GUNS[kind] || []).flatMap(([X, Y, Z]) => [[X, Y, Z], [X, -Y, Z]]);
    }
    spots(act, group) { const key = act * 4 + group; if (!this.sets.has(key)) this.sets.set(key, spotsOf(this.art, this.kind, act, group, this.colour)); return this.sets.get(key); }
}

// ---------------------------------------------------------------- damage

const FRESH = [188, 138, 82], CHAR = [30, 21, 15];         // broken wood, and the dark inside of a hull

/** Something drawn as spots: they move with `body` or, without one, stand where the ship is. The first `own` fill the picture on screen. */
const item = (list, body) => ({ n: list.rgb.length, own: list.own || 0, pos: Float32Array.from(list.pos), nor: Float32Array.from(list.nor), lit: Float32Array.from(list.lit), rgb: Uint32Array.from(list.rgb), body });
const bag = () => ({ pos: [], nor: [], lit: [], rgb: [], own: 0 });
const put = (b, s, j) => { b.pos.push(s.pos[3 * j], s.pos[3 * j + 1], s.pos[3 * j + 2]); b.nor.push(s.nor[3 * j], s.nor[3 * j + 1], s.nor[3 * j + 2]); b.lit.push(s.lit[j]); b.rgb.push(s.rgb[j]); };
const dab = (b, p, n, c) => { b.pos.push(...p); b.nor.push(...n); b.lit.push(shade(0, CE, SE)); b.rgb.push(pack(...c)); };

class Ship {
    /** `x, y` px0 in the world, `dir` 0 .. 16. */
    constructor(model, { x, y, dir, act = 0, seed = 1 }) { Object.assign(this, { model, x, y, dir, act, seed }); this.holes = []; this.lost = new Set(); this.skins = new Map(); this.views = new Map(); this.wreck = null; this.random = random(seed + 900); }
    get facing() { return Math.round(this.dir) & 15; }
    /** The spots of the present picture with the damage on them: those of all pictures, and which are gone. */
    skin(group = 0, act = this.act) {
        const key = act * 4 + group, s = this.model.spots(act, group);
        let k = this.skins.get(key);
        if (!k) this.skins.set(key, k = { ...s, raw: s.rgb, rgb: s.rgb.slice(), gone: new Uint8Array(s.n), done: 0 });
        for (; k.done < this.holes.length; ++k.done) this.bore(k, this.holes[k.done]);
        return k;
    }
    /** How deep the spot lies in a hole: > 0 inside, 0 .. -1 scorched around it. Planks break one by one, at different lengths. */
    depth(hole, X, Y, Z) {
        const x = X - hole.c[0], y = Y - hole.c[1], z = Z - hole.c[2], d = Math.hypot(x / 1.45, y, z), row = Math.floor((Z + .2 * Y) / 2.4);
        const deep = 1 - d / (hole.r * (.62 + .62 * hash(row, x > 0 ? 1 : 2, hole.seed)));
        return deep > -.2 && this.model.pole(X, Y, Z) ? -.2 : deep;             // a mast is splintered, never cut into pieces that hang in the air
    }
    /** Iron of the cannon `g`: the barrel with its muzzle, not the port around it. */
    barrel(g, k, j) {
        const Y = k.pos[3 * j + 1] * Math.sign(g[1]); if (Y < Math.abs(g[1]) - 24 || Math.abs(k.pos[3 * j] - g[0]) > 7.5) return false;
        const off = Math.hypot(k.pos[3 * j] - g[0], k.pos[3 * j + 2] - g[2]); if (off < 5 || off > 7.5) return off < 5;
        const c = k.raw[j], r = c & 255, b = c >> 16 & 255, all = r + (c >> 8 & 255) + b;
        return all < 80 || (all < 440 && b > .82 * r && b - r < 45);
    }
    bore(k, hole) {
        const { model } = this, [nx, ny, nz] = hole.n, reach = 2.2 * hole.r;
        for (const g of hole.guns) for (let j = 0; j < k.n; ++j) if (this.barrel(g, k, j)) k.gone[j] = 1;
        for (let j = 0; j < k.n; ++j) {
            const X = k.pos[3 * j], Y = k.pos[3 * j + 1], Z = k.pos[3 * j + 2];
            if (k.gone[j] || Math.abs(X - hole.c[0]) > reach || Math.abs(Y - hole.c[1]) > reach || Math.abs(Z - hole.c[2]) > reach) continue;
            const d = this.depth(hole, X, Y, Z), c = k.rgb[j], grain = hash(Math.floor(X / 5), Math.floor(Z / 2.4), hole.seed);
            if (d > 0) {
                if (!model.solid(X - 7 * nx, Y - 7 * ny, Z - 7 * nz)) { k.gone[j] = 1; continue; }
                const rib = Math.abs((X + 500) % 9) < 1.6 ? .5 : 0, edge = d < .2 ? 1 - d / .2 : 0, tone = CHAR.map((v, i) => v * (.7 + .6 * grain) * (1 + rib) + (FRESH[i] * (.6 + .5 * grain) - v) * edge);
                k.rgb[j] = pack(...tone);
            } else if (d > -.7) { const f = 1 - .5 * (1 + d / .7) * (.5 + .5 * grain); k.rgb[j] = pack((c & 255) * f, (c >> 8 & 255) * f, (c >> 16 & 255) * f); }
        }
    }
    /**
     * Picture `pic` with the damage on it: {w, h, ax, ay, ox, unit, px, depth}. Through a hole one sees what the other pictures know
     * to lie behind it, or the dark inside of the hull; never the sea, unless there is only air behind.
     */
    view(pic = this.facing, group = 0, act = this.act) {
        const key = (act * 4 + group) * 16 + pic, n = this.holes.length; let v = this.views.get(key);
        if (v && v.holes === n) return v;
        const k = n ? this.skin(group, act) : this.model.spots(act, group), im = k.ims[pic], { w, h, ax, ay } = im, { ox, unit } = k, { model } = this;
        this.views.set(key, v = { w, h, ax, ay, ox, unit, px: im.px, depth: k.depth[pic], holes: n, filled: [] });
        if (!n) return v;
        const px = v.px = im.px.slice(), depth = v.depth = v.depth.slice(), z = new Float32Array(w * h).fill(NaN), hollow = [], a = pictureAxes(pic);
        for (let q = 0, j = k.from[pic]; q < w * h; ++q) { if (!px[q]) continue; if (k.gone[j]) { px[q] = 0; z[q] = -1e9; hollow.push(q); } else px[q] = k.rgb[j]; ++j; }
        if (!hollow.length) return v;
        for (let j = 0; j < k.n; ++j) {
            if (k.gone[j]) continue;
            const X = k.pos[3 * j], Y = k.pos[3 * j + 1], Z = k.pos[3 * j + 2], near = X * a.nx + Y * a.ny, x = Math.floor((X * a.rx + Y * a.ry) / unit + ax + ox), y = Math.floor((near * SE - Z * CE) / unit + ay), q = y * w + x, d = near * CE + Z * SE;
            if (x >= 0 && y >= 0 && x < w && y < h && d > z[q]) { z[q] = d; px[q] = k.rgb[j]; }
        }
        for (let round = 0; round < 3; ++round) {       // spots of a turned picture leave gaps
            const add = [];
            for (const q of hollow) {
                if (px[q]) continue;
                let m = 0, r = 0, g = 0, b = 0, d = 0; for (const p of [q - 1, q + 1, q - w, q + w, q - w - 1, q - w + 1, q + w - 1, q + w + 1]) if (z[p] > -1e8) { const c = px[p]; ++m; r += c & 255; g += c >> 8 & 255; b += c >> 16 & 255; d += z[p]; }
                if (m > 2) add.push([q, pack(r / m, g / m, b / m), d / m]);
            }
            for (const [q, c, d] of add) { px[q] = c; z[q] = d; }
        }
        for (const q of hollow) {
            const r = (q % w + .5 - ax - ox) * unit, s = (Math.floor(q / w) + .5 - ay) * unit, d0 = depth[q], at = d => { const near = SE * s + CE * d; return [r * a.rx + near * a.nx, r * a.ry + near * a.ny, SE * d - CE * s]; };
            let d = d0; for (; d > d0 - 130 && !model.solid(...at(d)); d -= 2);
            const p = at(d0), inside = d > d0 - 130;
            if (px[q] && z[q] > (inside ? d : -1e8) - 4) { const c = px[q], f = z[q] > d0 - 12 ? 1 : .8; px[q] = pack((c & 255) * f, (c >> 8 & 255) * f, (c >> 16 & 255) * f); depth[q] = z[q]; }
            else if (inside || p[2] < model.slice(p[0]).hi) { const f = .7 + .6 * hash(Math.floor(p[0] / 5), Math.floor(p[2] / 2.4), 3); px[q] = pack(...CHAR.map(c => c * f)); depth[q] = inside ? d : d0 - 10; }
            else { px[q] = 0; depth[q] = NaN; continue; }
            v.filled.push(q);
        }
        return v;
    }
    /** World place of a body point. */
    place(p) { const q = apply(heading(this.dir), p); return [q[0] + this.x, q[1] + this.y, q[2]]; }
    /** A spot of the side that a shot from (fx, fy) meets: {p, n} in body axes. `high` = share of shots that go into the rigging. */
    aim(fx, fy, high = .16) {
        const s = this.model.spots(this.act, 0), H = heading(this.dir), v = unitv(apply(transpose(H), [fx - this.x, fy - this.y, 0])), rig = this.random() < high, { aft, fore, inHull, guns } = this.model;
        const up = guns.filter((g, i) => !this.lost.has(i) && g[1] * v[1] > 0), gun = !rig && up.length && this.random() < .55 ? up[Math.floor(this.random() * up.length)] : null;       // the gun deck draws the fire
        for (let i = 0; i < 4000; ++i) {
            const j = Math.floor(this.random() * s.n), p = [s.pos[3 * j], s.pos[3 * j + 1], s.pos[3 * j + 2]], n = [s.nor[3 * j], s.nor[3 * j + 1], s.nor[3 * j + 2]];
            if (p[0] < aft + 12 || p[0] > fore - 12 || p[2] < 7 || inHull(...p) === rig || dot(n, v) < (rig ? .1 : .55)) continue;
            if (gun && i < 3000 && Math.hypot(p[0] - gun[0], p[2] - gun[2]) > 9) continue;
            if (this.holes.some(h => Math.hypot(...sub(h.c, p)) < 1.3 * h.r)) continue;
            return { p, n: v };
        }
        return { p: [0, v[1] * this.model.beam / 2, 20], n: v };
    }
    /** The ball strikes: opens the hole and returns what it knocks out, as flying bodies with their own spots. */
    strike({ p, n }, r = 9 + 4 * this.random()) {
        if (!this.model.inHull(...p)) r *= .6;             // sails and ropes
        const hole = { c: p, n, r, seed: Math.floor(this.random() * 1e6), guns: [] }, k = this.skin(), H = heading(this.dir), out = [], me = this.facing, wood = [];
        const seeds = Array.from({ length: 5 + Math.floor(this.random() * 4) }, () => ({ c: p.map(v => v + (this.random() - .5) * 2 * r), bag: bag() }));
        for (const pic of [me, me + 4 & 15, me + 12 & 15]) for (let j = k.from[pic]; j < k.from[pic + 1]; ++j) {
            const q = [k.pos[3 * j], k.pos[3 * j + 1], k.pos[3 * j + 2]];
            if (k.gone[j] || Math.abs(q[0] - p[0]) > 2 * r || Math.abs(q[2] - p[2]) > 1.6 * r || this.depth(hole, ...q) <= .1) continue;
            if (wood.length < 60) wood.push(k.rgb[j]);
            let best = null, d = 1e9; for (const s of seeds) { const l = Math.hypot((q[0] - s.c[0]) / 1.8, q[1] - s.c[1], q[2] - s.c[2]); if (l < d) { d = l; best = s; } }
            put(best.bag, k, j);
        }
        // A cannon that is hit is torn out, barrel and all.
        this.model.guns.forEach((g, i) => {
            if (this.lost.has(i) || g[1] * p[1] < 0 || Math.hypot((g[0] - p[0]) / 1.3, g[2] - p[2]) > 1.25 * r + 3) return;
            this.lost.add(i); hole.guns.push(g); const b = bag();
            for (const pic of [me, me + 4 & 15, me + 12 & 15]) for (let j = k.from[pic]; j < k.from[pic + 1]; ++j) if (this.barrel(g, k, j)) put(b, { pos: k.pos, nor: k.nor, lit: k.lit, rgb: k.raw }, j);
            if (b.rgb.length > 8) { const it = this.loose(b, H, apply(H, n).map((v, a) => v * (30 + 70 * this.random()) + (this.random() - .5) * 60 + (a === 2 ? 60 + 90 * this.random() : 0)), 7); it.body.soak = .1; out.push(it); }
        });
        this.holes.push(hole);
        for (const s of seeds) if (s.bag.rgb.length > 8) out.push(this.loose(s.bag, H, apply(H, n).map((v, i) => v * (50 + 110 * this.random()) + (this.random() - .5) * 90 + (i === 2 ? 70 + 150 * this.random() : 0))));
        return { at: this.place(p), out: apply(H, n), chunks: out, wood };
    }
    /** Spots that come off as one body, thrown with speed `v`. */
    loose(list, R, v, spin = 9) {
        const n = list.rgb.length, O = [0, 0, 0]; for (let j = 0; j < 3 * n; ++j) O[j % 3] += list.pos[j] / n;
        const far = [0, 1, 2].map(a => { let m = 1; for (let j = 0; j < n; ++j) m = Math.max(m, Math.abs(list.pos[3 * j + a] - O[a])); return m; });
        return item(list, new Body({ x: this.place(O), R, O, v, level: this.model.level, w: [0, 1, 2].map(() => (this.random() - .5) * spin), far, soak: 4 + 7 * this.random() }));
    }
}

// ---------------------------------------------------------------- bodies

const STEP = 1 / 240;

/** A loose piece: flies, splashes, floats flat, takes on water and goes down. */
class Body {
    constructor(o) { Object.assign(this, { age: 0, wet: 0, ...o }); this.size = Math.max(...this.far); }
    step(dt, sea) {
        this.age += dt;
        const { x, v, w } = this, under = clamp(.5 - (x[2] - this.level) / 5, 0, 1);
        v[2] -= GRAVITY * dt;
        const air = Math.exp(-(this.cloth ? 2.6 : .25) * dt); v[0] *= air; v[1] *= air; v[2] *= this.cloth && v[2] < 0 ? Math.exp(-5 * dt) : air;
        if (under > 0) {
            if (!this.wet) { this.wet = this.age; sea.splash(x[0], x[1], this.level, Math.min(1, this.size / 26) * clamp(-v[2] / 200, .15, 1)); }
            const old = this.age - this.wet, lift = 2 * (1 - .52 * smooth(this.soak, this.soak + 3, old));
            v[2] += GRAVITY * lift * under * dt;
            const drag = Math.exp(-under * dt * 4.5); for (let k = 0; k < 3; ++k) v[k] *= drag;
            for (let k = 0; k < 3; ++k) w[k] *= Math.exp(-under * dt * 5);
            // It lies down flat: its thinnest side turns up.
            const thin = this.far.indexOf(Math.min(...this.far)), up = [this.R[thin], this.R[3 + thin], this.R[6 + thin]], s = up[2] < 0 ? -1 : 1, t = cross(up.map(q => q * s), [0, 0, 1]);
            for (let k = 0; k < 3; ++k) w[k] += t[k] * 22 * under * dt;
        }
        for (let k = 0; k < 3; ++k) x[k] += v[k] * dt;
        this.R = square(mul(turn(w.map(q => q * dt)), this.R));
    }
    get over() { return this.x[2] < this.level - 34; }
}

/** One half of a broken hull: floats on its samples, and the water comes in from the break. */
class Half {
    constructor(o) {
        Object.assign(this, { age: 0, slam: 0, ...o });
        this.G = this.far.map((_, k) => 3 / (this.far[(k + 1) % 3] ** 2 + this.far[(k + 2) % 3] ** 2));      // 1 / inertia of a block
        let t = 0; for (const s of this.samples) { const z = this.x[2] - this.level + apply(this.R, s.r)[2]; t += clamp(.5 - z / 12, 0, 1); }
        this.B = GRAVITY / t; this.drink = 1 - .72 * t / this.samples.length;        // full of water it is a little heavier than the sea
    }
    step(dt, sea) {
        this.age += dt;
        const { x, v, w, R, samples } = this, F = [0, 0, -GRAVITY], T = [0, 0, 0], N = samples.length; let deep = 0;
        for (const s of samples) {
            const r = apply(R, s.r), z = x[2] - this.level + r[2], in_ = clamp(.5 - z / 12, 0, 1); if (!in_) continue;
            deep += in_;
            const flood = this.drink * smooth(.3 + 10 * s.far * this.slow, (4 + 11 * s.far) * this.slow, this.age), p = cross(w, r), c = 7 * in_ / N;
            const f = [-(v[0] + p[0]) * c, -(v[1] + p[1]) * c, -(v[2] + p[2]) * c + this.B * in_ * (1 - flood)];
            for (let k = 0; k < 3; ++k) F[k] += f[k];
            const t = cross(r, f); for (let k = 0; k < 3; ++k) T[k] += t[k];
        }
        // Ballast keeps it upright; a list builds up as the water shifts to one side.
        const over = Math.atan2(R[7], R[8]), local = apply(transpose(R), T), spin = dot([R[0], R[3], R[6]], w), a = apply(R, local.map((q, k) => q * this.G[k] - (k === 0 ? 6 * (over - this.list * smooth(1, 9, this.age)) + 1.6 * spin : k === 1 ? 1.4 * (this.side ? 1 : -1) * smooth(2, 6, this.age) * (1 - smooth(11, 15, this.age)) : 0)));
        if (v[2] < -28 && deep > .3 * N && !this.slam) { this.slam = 1; sea.splash(x[0], x[1], this.level, 1.3); }
        for (let k = 0; k < 3; ++k) { v[k] += F[k] * dt; w[k] = (w[k] + a[k] * dt) * Math.exp(-.35 * dt); x[k] += v[k] * dt; }
        this.R = square(mul(turn(w.map(q => q * dt)), R));
    }
    at(p) { const q = apply(this.R, sub(p, this.O)); return q.map((s, k) => s + this.x[k]); }
    get over() { return this.x[2] < this.level - this.far[0] - 60; }
}

/** A mast with its yards and sails that still hangs on a hull half by its foot: leans, falls over and drags along. */
class Mast {
    constructor(o) { Object.assign(this, { age: 0, hit: 0, ...o }); this.x = this.half.at(this.O); }
    step(dt, sea) {
        this.age += dt;
        const { half, w, tall } = this, foot = half.at(this.O), axis = [this.R[2], this.R[5], this.R[8]], want = [half.R[2], half.R[5], half.R[8]];
        const hold = this.age < this.snaps ? 60 : 1.2, t = cross(axis, want), fall = cross(axis, [0, 0, -1]), rel = sub(w, half.w), top = foot[2] - half.level + axis[2] * tall * .7;
        const float = clamp(-top / 14, 0, 1), up = cross(axis, [0, 0, 1]), slow = this.age < this.snaps ? 9 : .5 + 5 * float;
        for (let k = 0; k < 3; ++k) w[k] += (t[k] * hold + fall[k] * 1.5 * GRAVITY / tall * .55 * (1 - float) + up[k] * float * 5 * (1 - half.age / 30) - rel[k] * slow) * dt;
        if (float && !this.hit) { this.hit = 1; const q = foot.map((v, k) => v + axis[k] * tall * .7); sea.splash(q[0], q[1], half.level, .9); }
        this.R = square(mul(turn(w.map(q => q * dt)), this.R)); this.x = foot;
    }
    get over() { return this.half.over; }
}

// ---------------------------------------------------------------- the end of a ship

const GAP = 15;                             // px0 of hull on each side of the break that is blown to pieces

/** Breaks `ship` in two around body X = `cut`: {items, halves, cut, ...}. Everything follows from the ship's seed. */
function wreck(ship, cut, group = 0) {
    const { model } = ship, rnd = random(ship.seed * 7 + 3), k = ship.skin(group), me = ship.facing, H = heading(ship.dir), unit = k.unit;
    // Where the planks tear: long and short ends side by side.
    const jag = (Y, Z, side) => { const a = hash(Math.floor(Z / 2.6), side, 11), b = hash(Math.floor(Y / 3), side, 23); return GAP * (.25 + .75 * a) + (a > .82 ? 16 : 0) + 7 * b + 5 * Math.sin(Z / 9 + 2 * side); };
    const masts = model.masts.map((m, i) => ({ ...m, half: m.X > cut ? 1 : 0, i, near: Math.abs(m.X - cut) }));
    const main = masts.slice().sort((a, b) => a.near - b.near)[0];
    // The mast next to the break is blown out in two pieces, the others stay on their half for a while.
    const parts = new Map(), part = name => { let b = parts.get(name); if (!b) parts.set(name, b = bag()); return b; }, crack = main ? main.foot + (main.top - main.foot) * (.4 + .15 * rnd()) : 0;
    const seeds = Array.from({ length: 34 }, (_, i) => { const s = model.slice(cut + (rnd() - .5) * 3 * GAP); return { c: [s.X, s.a + (s.b - s.a) * rnd(), s.lo + (s.hi - s.lo + 6) * rnd()], name: `chunk${i}` }; });
    const nameOf = (X, Y, Z) => {
        const pole = masts.some(m => Math.abs(X - m.X) < 7 && Math.abs(Y) < 7 && Z > m.foot + 4);        // masts break off at the deck
        if (!pole && model.inHull(X, Y, Z) || !masts.length) {
            const d = X - cut;
            if (d > jag(Y, Z, 1)) return 'fore'; if (d < -jag(Y, Z, 0)) return 'aft';
            let best = '', l = 1e9; for (const s of seeds) { const q = Math.hypot((X - s.c[0]) / 1.9, Y - s.c[1], Z - s.c[2]); if (q < l) { l = q; best = s.name; } }
            return best;
        }
        let m = masts[0]; for (const o of masts) if (Math.abs(o.X - X) < Math.abs(m.X - X)) m = o;
        return m === main ? (Z > crack + 4 * hash(Math.floor(X / 2), Math.floor(Y / 2)) ? 'top' : 'stump') : `mast${m.i}`;
    };
    const order = [me, ...[2, 4, 6, 8, 10, 12, 14].map(i => me + i & 15)];
    const view = pictureAxes(me), im = k.ims[me], deep = k.depth[me];
    const filled = () => {                      // what is seen through the holes
        const v = ship.view(me, group);
        for (const q of v.filled) {
            const r = (q % v.w + .5 - v.ax - v.ox) * unit, s = (Math.floor(q / v.w) + .5 - v.ay) * unit, d = v.depth[q], near = SE * s + CE * d, p = [r * view.rx + near * view.nx, r * view.ry + near * view.ny, SE * d - CE * s], c = v.px[q], b = part(nameOf(...p));
            dab(b, p, [CE * view.nx, CE * view.ny, SE], [c & 255, c >> 8 & 255, c >> 16 & 255]); b.own = b.rgb.length;
        }
    };
    order.forEach((pic, n) => {
        if (n === 1) filled();
        for (let j = k.from[pic]; j < k.from[pic + 1]; ++j) {
            if (k.gone[j]) continue;
            const X = k.pos[3 * j], Y = k.pos[3 * j + 1], Z = k.pos[3 * j + 2];
            if (n) {                                    // nothing may stick out of the picture on screen, or the ship would jump when it breaks
                const near = X * view.nx + Y * view.ny, x = Math.floor((X * view.rx + Y * view.ry) / unit + im.ax + k.ox), y = Math.floor((near * SE - Z * CE) / unit + im.ay), q = y * im.w + x;
                if (x < 0 || y < 0 || x >= im.w || y >= im.h || !(near * CE + Z * SE < deep[q] + 1.5)) continue;
            }
            const name = nameOf(X, Y, Z);
            if (n && !(name === 'fore' || name === 'aft') && pic !== (me + 8 & 15)) continue;      // shards and rigging are one layer thick
            const b = part(name); put(b, k, j); if (!n) b.own = b.rgb.length;
        }
    });
    // What no picture shows: the broken ends with their decks and ribs, and the ship's bottom.
    for (const [side, name] of [[0, 'aft'], [1, 'fore']]) {
        const b = part(name), s = side ? 1 : -1, slice = model.slice(cut + s * GAP);
        for (let Y = slice.a - 6; Y <= slice.b + 6; Y += unit) for (let Z = slice.lo - 14; Z <= slice.hi + 8; Z += unit) {
            const X0 = cut + s * jag(Y, Z, side), belly = Z < slice.lo, inside = q => model.solid(X0 + s * 2, Y + q[0], Z + q[1]) || (Z + q[1] < slice.lo + 2 && Math.hypot((Y + q[0] - (slice.a + slice.b) / 2) / ((slice.b - slice.a) / 2), (Z + q[1] - slice.lo) / 14) < 1);
            if (!inside([0, 0])) continue;
            const shell = !inside([4, 0]) || !inside([-4, 0]) || !inside([0, 4]) || !inside([0, -4]), deck = ((Z - slice.lo + 100) % 15) < 2.2, rib = ((Y + 200) % 13) < 1.8 && hash(Math.floor(Y / 13), side) > .35;
            const grain = .75 + .5 * hash(Math.floor(Y), Math.floor(Z), side), back = shell || deck ? 2 * hash(Math.floor(Y / 2), Math.floor(Z / 2)) : rib ? 5 : 11 + 8 * hash(Math.floor(Y / 6), Math.floor(Z / 5));
            const c = shell || deck ? FRESH.map(v => v * grain * (belly ? .6 : .95)) : rib ? FRESH.map(v => v * .5 * grain) : CHAR.map(v => v * grain * 1.1);
            dab(b, [X0 + s * back, Y, Z], [-s * .9, 0, .44], c);
        }
    }
    for (const s of model.hull) {
        const side = s.X > cut ? 1 : 0, w = (s.b - s.a) / 2, D = 15 * Math.min(1, w / 18), b = part(side ? 'fore' : 'aft'), steps = Math.ceil(Math.PI * Math.max(w, D) / unit);
        if (Math.abs(s.X - cut) < GAP * .8) continue;
        for (let dx = 0; dx < CELL; dx += unit) for (let i = 0; i <= steps; ++i) {
            const a = Math.PI * i / steps, g = .8 + .35 * hash(Math.floor(i * unit / 3), Math.floor((s.X + dx) / 17)) - (Math.floor(i * unit) % 4 === 0 ? .2 : 0);
            dab(b, [s.X + dx, (s.a + s.b) / 2 + w * Math.cos(a), s.lo + 2 - D * Math.sin(a)], [0, Math.cos(a), -Math.sin(a)], [82 * g, 66 * g, 44 * g]);
        }
    }
    const items = [], halves = [];
    for (const [side, name] of [[0, 'aft'], [1, 'fore']]) {
        const s = side ? 1 : -1, end = side ? model.fore : model.aft, near = cut + s * GAP, cs = model.hull.filter(q => side ? q.X > near : q.X < near);
        let mid = 0, all = 0; for (const q of cs) { const m = Math.max(0, model.level + 6 - q.lo) * (q.b - q.a + 4); mid += m * q.X; all += m; } mid /= all;       // it floats level at first
        const hi = Math.max(...cs.map(q => q.hi)), O = [mid, 0, model.level - 9], samples = [];
        for (const q of cs) if (Math.round(q.X / CELL) % 4 === 0) for (let y = -1; y <= 1; ++y) for (let z = q.lo - 10; z < q.hi; z += 9) samples.push({ r: [q.X - mid, (q.a + q.b) / 2 + y * (q.b - q.a) / 3, z - O[2]], far: Math.abs(q.X - near) / Math.abs(end - near) });
        const f = apply(H, [s, 0, 0]), over = apply(H, [0, s, 0]);
        // The blast lifts the broken ends; they come down hard and drink.
        const h = new Half({ x: ship.place(O), R: H, O, samples, level: model.level, far: [Math.abs(end - near) / 2, model.beam / 2, hi / 2 + 8], v: [f[0] * 34, f[1] * 34, 46], w: over.map((v, i) => v * -.3 + H[3 * i] * (rnd() - .5) * .5), slow: 1 + .25 * rnd(), list: (rnd() < .5 ? -1 : 1) * (.2 + .35 * rnd()), side, name, near, end });
        halves.push(h); items.push(item(parts.get(name), h));
    }
    const fling = (name, v, extra) => { const b = parts.get(name); if (!b || b.rgb.length < 6) return null; const it = ship.loose(b, H, v, extra.spin); Object.assign(it.body, extra); items.push(it); return it; };
    for (const m of masts) {
        if (m === main) {
            const s = (rnd() < .5 ? -1 : 1), side = apply(H, [.3 * (rnd() - .5), s, 0]);
            fling('top', [side[0] * 70, side[1] * 70, 235], { spin: 2.2, soak: 7 }); fling('stump', [side[0] * -45, side[1] * -45, 165], { spin: 4, soak: 5 });
            continue;
        }
        const b = parts.get(`mast${m.i}`); if (!b) continue;
        const out = apply(H, [0, rnd() < .5 ? -1 : 1, 0]);
        items.push(item(b, new Mast({ half: halves[m.half], O: [m.X, 0, m.foot], R: H, w: cross([0, 0, 1], out).map(v => v * .35), tall: m.top - m.foot, snaps: .5 + 2.6 * rnd() })));
    }
    for (const s of seeds) {
        const d = apply(H, unitv([(s.c[0] - cut) / 20 + rnd() - .5, s.c[1] / 24, .25 + rnd()])), p = 130 + 230 * rnd();
        fling(s.name, d.map(v => v * p + (rnd() - .5) * 40), { spin: 13, soak: 3 + 8 * rnd(), hot: rnd() < .45 ? 1 : 0 });
    }
    return { items, halves, cut, age: 0, at: ship.place([cut, 0, 24]) };
}

module.exports = { Model, Ship, Body, wreck, heading, pictureAxes, hash, clamp, smooth, pack, turn, STEP, FRESH, CHAR, SE, CE, HALF };
