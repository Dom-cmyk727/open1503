// Blood and gore for the ragdolls: an option of its own that leaves the fall itself untouched (showcase; page and node).
//
// Made from a finished fall, so everything is a function of the time since the hit: the limbs that come off (melee: one,
// cut; cannon: one to three, torn; shots: none) and how they fly, every drop and where it lands, the smears of a wound
// that drags over the ground, and the pools. Units and axes are those of ragdoll.js.
'use strict';
(function (root) {
const K = typeof require === 'undefined' ? root.RagdollKit : require('./ragdoll.js');
const { P, PART, TILE_W, GRAVITY, RADIUS, AMBIENT } = K, { sub, dot, cross, unitv, mul, apply, between, transpose } = K.vec;
const SE = .5, HALF = Math.SQRT1_2, TAU = 2 * Math.PI;
const STAY = 20000, SOAK = 9000;            // ms the blood lies on the ground, the last of them soaking away
const FINE = [[-.25, -.33], [.25, -.33], [-.25, 0], [.25, 0], [-.25, .33], [.25, .33]];         // small stains are drawn finer than a pixel

/**
 * The three kinds of hit. `limbs` = how many come off, least and most. The first splash is made of `rays` of drops, up to
 * `speed` (px0 / s) fast, mostly along the blow (`along`), sideways like a blade (`across`), scattered (`wide`) and up;
 * `flow` = drops per second from the wound afterwards; `soak` = how far the blood spreads over the clothes, `pool` = over
 * the ground (px0); `bits` = scraps of flesh and cloth.
 */
const GORE = {
    melee: { limbs: [1, 1], rays: 24, speed: 140, along: .5, across: 1, wide: .4, up: 95, flow: 130, soak: 8, pool: 19, bits: 0 },
    ranged: { limbs: [0, 0], rays: 18, speed: 240, along: 1.2, across: 0, wide: .3, up: 55, flow: 100, soak: 7, pool: 20, bits: 0 },
    cannon: { limbs: [1, 3], rays: 48, speed: 330, along: .7, across: 0, wide: .9, up: 210, flow: 140, soak: 10, pool: 24, bits: 12 },
};
// The colours, [red, green, blue]: blood on the ground where it lies thick, what is added where it is thin, blood soaked into
// cloth and skin, drops in the air, flesh.
const RED = { thick: [134, 9, 9], thin: [70, 20, 14], cloth: [122, 8, 8], drop: [166, 15, 12], flesh: [178, 38, 32] };
// Where a limb can come off: its parts, its joints, how far along the first bone, how thick it is there (px0), and how likely.
const CUTS = [{ parts: [PART.HEAD], joints: [P.neck, P.head], at: [.3, .45], thick: 5.5, melee: 1.3, cannon: .7 }];
for (const [arm, fore, thigh, shin, sh, el, ha, hip, kn, ft] of [[PART.ARM_L, PART.FORE_L, PART.THIGH_L, PART.SHIN_L, P.shL, P.elL, P.haL, P.hipL, P.knL, P.ftL],
    [PART.ARM_R, PART.FORE_R, PART.THIGH_R, PART.SHIN_R, P.shR, P.elR, P.haR, P.hipR, P.knR, P.ftR]]) CUTS.push(
    { parts: [arm, fore], joints: [sh, el, ha], at: [.3, .7], thick: 4, melee: 1.5, cannon: 1 }, { parts: [fore], joints: [el, ha], at: [.15, .5], thick: 3.6, melee: 1, cannon: .6 },
    { parts: [thigh, shin], joints: [hip, kn, ft], at: [.4, .8], thick: 5.2, melee: .5, cannon: 1.5 }, { parts: [shin], joints: [kn, ft], at: [.15, .5], thick: 4.2, melee: .5, cannon: 1 });

const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v)), mix = (a, b, u) => a.map((v, k) => v + (b[k] - v) * u);
const pack = (r, g, b) => (0xff000000 | clamp(Math.round(b), 0, 255) << 16 | clamp(Math.round(g), 0, 255) << 8 | clamp(Math.round(r), 0, 255)) >>> 0;
/** Smooth noise over the body, about -1 .. 1. */
const ripple = (q, s) => (Math.sin(1.7 * q[0] + s) + Math.sin(2.1 * q[1] + 2 * s) + Math.sin(1.4 * q[2] + 3 * s)) / 2;
/** The colour of cloth or skin `c` under a layer of blood `w` thick. */
function stained(c, w) {
    const r = Math.exp(-w), o = Math.exp(-2.6 * w), own = 1 - Math.exp(-1.3 * w);
    return pack((c & 255) * r + RED.cloth[0] * own, (c >> 8 & 255) * o + RED.cloth[1] * own, (c >> 16 & 255) * o + RED.cloth[2] * own);
}

/** A limb that has come off: its joints, starting at the cut, fly, bounce and come to rest by themselves. */
class Limb extends K.Fall {
    constructor(fall, cut, push, spin) {
        super(fall.ground);
        const [a, b] = fall.poses, start = i => b.joints[i].map((v, k) => (v - a.joints[i][k]) / b.t), [from, ...to] = cut.joints;
        this.parts = cut.parts; this.turnBody = fall.turnBody; this.bounce = .2;
        this.rest = [mix(fall.rest[from], fall.rest[to[0]], cut.f), ...to.map(i => fall.rest[i])];
        this.p = this.rest.map(r => r.map((v, k) => v + fall.at[k]));
        this.radius = this.rest.map((r, i) => Math.min(i ? RADIUS[to[i - 1]] : 2, r[2]));
        const mid = this.rest.reduce((s, r) => s.map((v, k) => v + r[k] / this.rest.length), [0, 0, 0]);
        this.v = this.rest.map((r, i) => { const w = cross(spin, sub(r, mid)); return (i ? start(to[i - 1]) : mix(start(from), start(to[0]), cut.f)).map((v, k) => .5 * v + push[k] + w[k]); });
        this.at = [this.p[0][0], this.p[0][1], fall.at[2]];
        this.links = this.rest.slice(1).map((r, i) => { const l = Math.hypot(...sub(r, this.rest[i])); return [i, i + 1, l, l]; });
        if (to[1]) { const l = this.links[0][2] + this.links[1][2], now = Math.hypot(...sub(this.rest[2], this.rest[0])); this.links.push([0, 2, Math.min(now, .45 * l), Math.max(now, .98 * l)]); }
        this.last = { d: unitv(sub(this.rest[1], this.rest[0])), R: [1, 0, 0, 0, 1, 0, 0, 0, 1] };
        this.pose();
        this.run(1e9);
    }
    step(dt) {
        const { p, v } = this, old = p.map(q => q.slice());
        for (let i = 0; i < p.length; ++i) { v[i][2] -= GRAVITY * dt; for (let k = 0; k < 3; ++k) p[i][k] += v[i][k] * dt; }
        for (let it = 0; it < 3; ++it) for (const [i, j, lo, hi] of this.links) {
            const d = sub(p[j], p[i]), l = Math.hypot(...d) || 1e-6, f = (l - clamp(l, lo, hi)) / l / 2;
            for (let k = 0; k < 3; ++k) { p[i][k] += d[k] * f; p[j][k] -= d[k] * f; }
        }
        this.land(old, dt);
        this.tick(dt);
    }
    pose() {
        const { p, rest } = this, m = new Float64Array(144);
        let R = null;
        this.parts.forEach((part, i) => {
            const e = unitv(sub(p[i + 1], p[i]));
            R = R ? mul(between(unitv(apply(R, sub(rest[i + 1], rest[i]))), e), R) : mul(between(this.last.d, e), this.last.R);
            if (!i) this.last = { d: e, R };
            const o = apply(R, rest[i]);
            m.set(mul(R, this.turnBody), 12 * part);
            for (let k = 0; k < 3; ++k) m[12 * part + 9 + k] = p[i][k] - o[k];
        });
        this.poses.push({ m, root: p[0].slice(), t: this.time });
    }
}

/** Where the spot `q` (body axes) of a part is in a pose, and which way the direction `n` points there. */
const where = ({ m }, part, q) => { const b = 12 * part; return [0, 3, 6].map((r, k) => m[b + r] * q[0] + m[b + r + 1] * q[1] + m[b + r + 2] * q[2] + m[b + 9 + k]); };
const facing = ({ m }, part, n) => { const b = 12 * part; return [0, 3, 6].map(r => m[b + r] * n[0] + m[b + r + 1] * n[1] + m[b + r + 2] * n[2]); };

class Blood {
    /** All the blood of `fall`, whose body `first` (zoom step 0) shows where the wound is. `hit` = key of GORE. */
    constructor(fall, first, hit, seed) {
        const g = this.gore = GORE[hit], rnd = this.random = K.random(seed + 90210), blow = apply(transpose(fall.turnBody), fall.dir);      // never the fall's own dice
        this.fall = fall; this.seed = seed % 97; this.drops = []; this.bits = []; this.stains = []; this.pools = []; this.layers = new Map();
        this.torn = hit === 'cannon'; this.end = fall.time;
        const round = (n = 1) => { const a = rnd() * TAU, z = 2 * rnd() - 1, r = Math.sqrt(1 - z * z) * n; return [r * Math.cos(a), r * Math.sin(a), z * n]; };
        const side = rnd() < .5 ? -1 : 1, across = cross([0, 0, 1], fall.dir).map(v => v * side);
        this.cuts = this.pick(first.rig.J, hit, blow, round);
        const some = (lo, hi) => lo + (hi - lo) * rnd();
        this.limbs = this.cuts.map(c => {           // cut off: aside, clear of the body; torn off: anywhere
            const q = apply(fall.turnBody, c.q), l = Math.hypot(q[0], q[1]), out = l > 3 ? [q[0] / l, q[1] / l] : across, off = round(), s = this.torn ? some(20, 110) : some(45, 80), d = this.torn ? some(0, 80) : some(5, 40);
            return new Limb(fall, c, [0, 1].map(k => fall.dir[k] * d + (out[k] + (this.torn ? off[k] : .3 * across[k])) * s).concat(this.torn ? some(50, 230) : some(80, 150)), round(this.torn ? 14 : 9));
        });
        // Where it bleeds: {falls, part, spot, way out, share of the flow, share of the pool}.
        this.wounds = this.cuts.flatMap((c, i) => [{ fall, part: c.parts[0], q: c.q, n: c.u, flow: 1, pool: 1 }, { fall: this.limbs[i], part: c.parts[0], q: c.q, n: c.u.map(v => -v), flow: .35, pool: .5 }]);
        if (!this.cuts.length) this.wounds.push(...this.hole(first, blow).map((w, i) => ({ fall, ...w, flow: i ? .8 : .2, pool: i ? 1 : .35 })));
        const own = this.cuts.length ? this.wounds.filter(w => w.fall === fall) : [this.wounds[1]];         // a shot splashes where it comes out
        // The first splash: heavy drops stay near, fine ones fly far.
        for (let i = 0; i < g.rays + g.bits; ++i) {
            const w = own[i % own.length], out = round(), a = across.map(v => v * g.across * rnd()), way = [0, 1].map(k => fall.dir[k] * g.along + a[k] + out[k] * g.wide), l = Math.hypot(...way) || 1;
            const fast = g.speed * (.3 + .7 * rnd()), v = [way[0] / l * fast, way[1] / l * fast, g.up * (rnd() * 1.3 - .15)], p = where(fall.poses[0], w.part, w.q).map((c, k) => c + out[k] * 1.5);
            if (i >= g.rays) this.scrap(p, v, first);
            else for (let n = 6 + 6 * rnd(), k = rnd(); k < n; ++k) { const u = k / n, off = round(9); this.drip(0, p, v.map((c, a) => c * (.15 + .85 * u) + off[a]), .2 + .8 * (1 - u) * rnd() ** 1.5); }
        }
        for (const w of this.wounds) this.bleed(w, round);
        this.stains.sort((a, b) => a.t - b.t);
    }

    /** Which limbs come off: likely those near the wound on the side of the blow. The hand that keeps the weapon stays on. */
    pick(J, hit, blow, round) {
        const rnd = this.random, [least, most] = this.gore.limbs, held = this.fall.grip && this.fall.hit.grip ? this.fall.grip.ha : -1, out = [];
        let left = CUTS.map(c => {
            const [a, b] = c.joints, f = c.at[0] + (c.at[1] - c.at[0]) * rnd(), q = mix(J[a], J[b], f), tilt = round(this.torn ? .3 : .55);
            return { ...c, f, q, u: unitv(unitv(sub(J[b], J[a])).map((v, k) => v + tilt[k])), odds: c.joints.includes(held) ? 0 : c[hit] * Math.exp(-dot(q, blow) / 9 - ((q[2] - this.fall.wound) / 24) ** 2) };
        });
        for (let n = least + Math.floor((most - least + 1) * rnd()); n > 0; --n) {
            let at = rnd() * left.reduce((s, c) => s + c.odds, 0);
            const c = left.find(o => (at -= o.odds) < 0);
            if (!c) break;
            out.push(c);
            left = left.filter(o => !o.joints.some(j => c.joints.includes(j)));
        }
        return out;
    }
    /** Where a shot goes in and comes out: the skin at the height of the wound, farthest against and along the blow. */
    hole(body, blow) {
        const { J, H } = body.rig, up = clamp((this.fall.wound / H - .5) / .29, 0, 1), mid = mix(mix(J[P.hipL], J[P.hipR], .5), mix(J[P.shL], J[P.shR], .5), up), best = [-1e9, -1e9], at = [0, 0];
        for (let j = 0; j < body.n; ++j) {
            if (body.part[j] !== PART.CHEST && body.part[j] !== PART.HIPS) continue;
            const q = sub([body.pos[3 * j], body.pos[3 * j + 1], body.pos[3 * j + 2]], mid), d = dot(q, blow), off = 2 * Math.hypot(...q.map((v, k) => v - d * blow[k]));
            if (-d - off > best[0]) { best[0] = -d - off; at[0] = j; }
            if (d - off > best[1]) { best[1] = d - off; at[1] = j; }
        }
        return at.map((j, i) => ({ part: body.part[j], q: [body.pos[3 * j], body.pos[3 * j + 1], body.pos[3 * j + 2]], n: blow.map(v => i ? v : -v) }));
    }

    /** Flies from `p` with speed `v` from time `t` on: when and where it lands. */
    hop(t, p, v) {
        const deep = Math.max(0, p[2] - this.fall.ground(p[0] / K.TILE, p[1] / K.TILE)), fly = (v[2] + Math.sqrt(v[2] * v[2] + 2 * GRAVITY * deep)) / GRAVITY;       // shortcut: flat ground, step along the slope in the game
        return { t, p, v, end: t + fly, x: p[0] + v[0] * fly, y: p[1] + v[1] * fly, down: GRAVITY * fly - v[2] };
    }
    /** A drop of radius `r`; its stain is longer the flatter it lands. */
    drip(t, p, v, r) {
        const d = this.hop(t, p, v), b = 1.8 * r;
        this.drops.push({ ...d, r });
        this.stains.push({ t: d.end, x: d.x, y: d.y, a: b * Math.min(4, Math.hypot(1, Math.hypot(v[0], v[1]) / (d.down + 1))), b, turn: Math.atan2(v[1], v[0]), h: .9, wild: .15 });
    }
    /** A scrap of flesh, or of the uniform, that bounces once and stays. */
    scrap(p, v, body) {
        const rnd = this.random, one = this.hop(0, p, v), two = this.hop(one.end, [one.x, one.y, 0], [.35 * v[0], .35 * v[1], .3 * one.down]), bright = c => Math.max(c & 255, c >> 8 & 255, c >> 16 & 255) - Math.min(c & 255, c >> 8 & 255, c >> 16 & 255);
        const c = [0, 0, 0, 0].map(() => body.rgb[Math.floor(rnd() * body.n)]).reduce((a, b) => bright(a) > bright(b) ? a : b);        // his coat rather than his boots
        this.bits.push({ hops: [one, two], r: .6 + .6 * rnd(), turn: rnd() * TAU, c: rnd() < .3 ? stained(c, .3) : pack(...mix([0, 0, 0], RED.flesh, .8 + .25 * rnd())) });
        for (const h of [one, two]) this.stains.push({ t: h.end, x: h.x, y: h.y, a: 2.6, b: 1.9, turn: Math.atan2(v[1], v[0]), h: .8, wild: .3 });
    }
    /** A wound on its way: spurts with every heartbeat, a smear that runs dry where it drags over the ground, a pool where it ends. */
    bleed(w, round) {
        const { poses } = w.fall, g = this.gore, rnd = this.random, n = poses.length - 1, low = q => q[2] - this.fall.ground(q[0] / K.TILE, q[1] / K.TILE), end = where(poses[n], w.part, w.q);
        let due = 0, slid = 0, calm = n, last = where(poses[0], w.part, w.q);
        for (let i = 1; i <= n; ++i) {
            const { t } = poses[i], dt = t - poses[i - 1].t, q = where(poses[i], w.part, w.q), v = q.map((c, k) => (c - last[k]) / Math.max(dt, 1e-3)), out = facing(poses[i], w.part, w.n), beat = Math.max(0, Math.sin(TAU * t / .42)) ** 2;
            for (due += g.flow * w.flow * dt * Math.exp(-t / .8) * (.3 + 1.6 * beat); due > 1; --due) {
                const jet = (20 + 95 * beat) * (.4 + .6 * rnd()) * Math.exp(-t / 1.2), off = round(14);
                this.drip(t - dt * rnd(), q, v.map((c, k) => .7 * c + out[k] * jet + off[k]), .3 + .6 * rnd() ** 2);
            }
            const speed = Math.hypot(v[0], v[1]);
            if (low(q) < 5 && speed > 8) {
                slid += speed * dt;
                this.stains.push({ t, x: q[0], y: q[1], a: 1.6 + speed * dt, b: 1.3 + .6 * w.flow, turn: Math.atan2(v[1], v[0]), h: (.3 * w.flow + .08) * Math.exp(-slid / 18), wild: .25 });
            }
            last = q;
        }
        while (calm > 1 && Math.hypot(...sub(where(poses[calm - 1], w.part, w.q), end)) < 6) --calm;
        const way = facing(poses[n], w.part, w.n), size = g.pool * w.pool * (.85 + .3 * rnd());
        for (let i = 0; i < 6; ++i) {           // round blots that run into each other
            const a = (i + rnd()) * TAU / 5, r = i ? size * (.4 + .35 * rnd()) : 0, b = size * (i ? .3 + .35 * rnd() : .75);
            this.pools.push({ t: poses[calm].t + (i ? .25 + .9 * rnd() : 0), x: end[0] + way[0] * 3 + r * Math.cos(a), y: end[1] + way[1] * 3 + r * Math.sin(a), a: b * (1 + .3 * rnd()), b, turn: a, h: 1.6, wild: .12 });
        }
    }

    /**
     * The pieces of a carved body: what is left of him, then the limbs. The cut faces are closed with flesh and bone, spun
     * from the skin around the cut to the bone in its middle; a cannon leaves them ragged.
     */
    pieces(body) {
        const { cuts, wounds, seed } = this, unit = 84 / TILE_W[body.group], rag = this.torn ? 1.5 : 0, NAMES = ['pos', 'nor', 'lit', 'rgb', 'part', 'other', 'share', 'cast', 'wet'];
        const out = [0, ...cuts].map(() => Object.fromEntries(NAMES.map(k => [k, []])));
        const add = (k, q, n, lit, rgb, part, other, share, cast, raw) => {
            const o = out[k];
            let wet = 9;            // 0 = at a wound, 1 = where the blood ends on the clothes
            for (const w of wounds) if (k ? w.fall === this.limbs[k - 1] : w.fall === this.fall) wet = Math.min(wet, Math.max(0, Math.hypot(...sub(q, w.q)) + 1.5 * ripple(q, seed)) / (k || part === PART.WEAPON ? 4.5 : this.gore.soak));
            o.pos.push(...q); o.nor.push(...n); o.lit.push(lit); o.rgb.push(rgb); o.part.push(part); o.other.push(other); o.share.push(share); o.cast.push(cast); o.wet.push(raw ? 9 : wet);
        };
        /** How far beyond the cut a spot is. */
        const beyond = (c, q) => { const d = dot(sub(q, c.q), c.u); return d + rag * ripple(q.map((v, k) => v - d * c.u[k]), seed); };
        for (let j = 0; j < body.n; ++j) {
            const q = [body.pos[3 * j], body.pos[3 * j + 1], body.pos[3 * j + 2]], n = [body.nor[3 * j], body.nor[3 * j + 1], body.nor[3 * j + 2]], part = body.part[j];
            const k = cuts.findIndex(c => c.parts.includes(part) && (part !== c.parts[0] || beyond(c, q) > 0)) + 1;
            add(k, q, n, body.lit[j], body.rgb[j], part, body.other[j], k && !cuts[k - 1].parts.includes(body.other[j]) ? 0 : body.share[j], body.cast[j]);
            cuts.forEach((c, i) => {
                if (part !== c.parts[0] || Math.abs(beyond(c, q)) > .8 * unit) return;
                const d = dot(sub(q, c.q), c.u), mid = c.q.map((v, a) => v + d * c.u[a]), r = Math.hypot(...sub(q, mid));
                if (r > c.thick) return;
                for (let h = 0, steps = Math.ceil(r / (.42 * unit)); h < steps; ++h) {
                    const u = h / steps, at = mix(mid, q, u), bone = r * u < .24 * c.thick, shade = .8 + .35 * ripple(at.map(v => 1.7 * v), seed + 5);
                    const rgb = bone ? pack(228, 206, 176) : pack(...RED.flesh.map(v => v * shade)), over = bone && this.torn ? 1.6 : 0;       // torn bones stick out
                    add(0, at.map((v, a) => v + over * c.u[a]), c.u, AMBIENT + .45, rgb, part, part, 0, 0, true);
                    add(i + 1, at, c.u.map(v => -v), AMBIENT + .45, rgb, part, part, 0, 0, true);
                }
            });
        }
        return out.map(o => ({
            ...body, n: o.part.length, pos: Float64Array.from(o.pos), nor: Float32Array.from(o.nor), lit: Float32Array.from(o.lit), rgb: Uint32Array.from(o.rgb),
            part: Uint8Array.from(o.part), other: Uint8Array.from(o.other), share: Float32Array.from(o.share), cast: Uint8Array.from(o.cast), wet: Float32Array.from(o.wet),
        }));
    }
    /** Picture of a piece, like K.photo(); the blood has spread as far as it will when the body lies still. */
    photo(piece, fall, index, rot) {
        const pose = fall.poses[index], u = 1.15 * (1 - Math.exp(-3 * pose.t / this.end)) / (1 - Math.exp(-3));
        const rgb = piece.rgb.map((c, j) => { const w = (u - piece.wet[j]) * 3; return w > 0 ? stained(c, Math.min(w, 1.6)) : c; });
        return K.draw({ ...piece, rgb }, pose, fall.place(pose), rot);
    }

    /** What is in the air (or a scrap on the ground) `ms` after the hit: [spot, spot a moment ago, radius, colour]. World px0. */
    flying(ms) {
        const t = ms / 1000, out = [], on = (h, t) => { const s = t - h.t; return [h.p[0] + h.v[0] * s, h.p[1] + h.v[1] * s, h.p[2] + h.v[2] * s - GRAVITY / 2 * s * s]; };
        for (const d of this.drops) if (t > d.t && t < d.end) out.push([on(d, t), on(d, Math.max(d.t, t - .012)), d.r, pack(...RED.drop)]);
        for (const b of this.bits) if (t > 0) {         // shreds, tumbling until they lie
            const h = t < b.hops[0].end ? b.hops[0] : b.hops[1], lies = t >= h.end, q = lies ? [h.x, h.y, b.r * .6] : on(h, t), a = b.turn + 13 * Math.min(t, h.end), l = 2.2 * b.r;
            out.push([q, [q[0] + l * Math.cos(a), q[1] + l * Math.sin(a), q[2] + (lies ? 0 : l * Math.sin(2 * a))], b.r, b.c]);
        }
        return out;
    }

    /**
     * The blood on the ground `ms` after the hit, as one picture anchored where the soldier stood, for a view and zoom step.
     * Pictures change every `every` poses, like those of the body.
     */
    puddle(ms, rot, group, every) {
        const key = rot * 4 + group, t = ms / 1000;
        let l = this.layers.get(key);
        if (!l) this.layers.set(key, l = this.layer(rot, group));
        const grows = l.pools.some(p => t > p.t && l.at < p.t + 7), lands = l.next < this.stains.length && this.stains[l.next].t <= t;
        if (l.pic && (t < l.at + every * K.POSE_MS / 1000 || !(grows || lands))) return l.pic;
        for (; l.next < this.stains.length && this.stains[l.next].t <= t; ++l.next) {
            const q = this.stains[l.next], soft = 4 * Math.max(1, q.b * l.s);
            this.reach(l, q, FINE, (i, edge, d) => { if (d < edge) l.thick[i] += q.h * Math.min(1, (edge - d) * soft) / FINE.length; });
        }
        const wet = l.thick.slice(), px = new Uint32Array(l.w * l.h);
        for (const p of l.pools) if (t > p.t) {
            const size = Math.sqrt(1 - Math.exp(-(t - p.t) / 1.2));
            for (let n = 0; n < p.i.length; ++n) { const deep = p.edge[n] - p.d[n] / size; if (deep > 0) wet[p.i[n]] += p.h * Math.min(1, deep * 2.2); }
        }
        for (let q = 0; q < wet.length; ++q) if (wet[q] > .06) {
            // Thin blood is a red tint of the ground, thick blood dark and nearly opaque; its rim shines where it faces the lamp.
            const h = wet[q] - .06, c = Math.exp(-.8 * h), rim = clamp(((wet[q - 1] || 0) - (wet[q + 1] || 0)) * .68 + ((wet[q - l.w] || 0) - (wet[q + l.w] || 0)) * .53, 0, 1) * Math.min(1, h) * 38;
            px[q] = (pack(...RED.thick.map((v, k) => v + RED.thin[k] * c + (k ? .6 : 1) * rim)) & 0xffffff | Math.round(255 * .88 * (1 - Math.exp(-1.7 * h))) << 24) >>> 0;
        }
        l.at = t;
        return l.pic = { w: l.w, h: l.h, ax: l.ax, ay: l.ay, px };
    }
    layer(rot, group) {
        const s = TILE_W[group] / 84, box = [0, 0, 0, 0];
        const to = (x, y) => { const [a, b] = K.turnView(x - this.fall.at[0], y - this.fall.at[1], rot); return [(b - a) * HALF * s, (a + b) * HALF * s * SE]; };
        for (const q of [...this.stains, ...this.pools]) { const [x, y] = to(q.x, q.y), r = 1.6 * q.a * s + 2; box[0] = Math.min(box[0], x - r); box[1] = Math.min(box[1], y - r); box[2] = Math.max(box[2], x + r); box[3] = Math.max(box[3], y + r); }
        const ax = Math.ceil(-box[0]), ay = Math.ceil(-box[1]), w = ax + Math.ceil(box[2]) + 1, h = ay + Math.ceil(box[3]) + 1;
        // A step right and a step down in the picture, over the ground (world px0).
        const right = K.turnView(-HALF / s, HALF / s, 4 - rot & 3), down = K.turnView(HALF / s / SE, HALF / s / SE, 4 - rot & 3);
        const l = { s, to, ax, ay, w, h, right, down, thick: new Float32Array(w * h), next: 0, at: -1, pic: null };
        l.pools = this.pools.map(p => { const i = [], edge = [], d = []; this.reach(l, p, [[0, 0]], (...v) => { if (v[2] < v[1]) { i.push(v[0]); edge.push(v[1]); d.push(v[2]); } }); return { t: p.t, h: p.h, i, edge, d }; });
        return l;
    }
    /** Every pixel the blot `q` may cover, seen from the spots `at` in it: each(pixel, where the wild edge is that way, distance from the middle), 1 = the plain ellipse. */
    reach(l, q, at, each) {
        const [cx, cy] = l.to(q.x, q.y), r = 1.6 * q.a * l.s + 1, c = Math.cos(q.turn), s = Math.sin(q.turn), f = 7 * q.x + 3 * q.y;
        for (let y = Math.floor(cy - r); y <= cy + r; ++y) for (let x = Math.floor(cx - r); x <= cx + r; ++x) for (const [ox, oy] of at) {
            const dx = x + .5 + ox - cx, dy = y + .5 + oy - cy, X = dx * l.right[0] + dy * l.down[0], Y = dx * l.right[1] + dy * l.down[1], u = (X * c + Y * s) / q.a, v = (Y * c - X * s) / q.b, d = Math.hypot(u, v), e = d < 2 && Math.atan2(v, u);
            each((y + l.ay) * l.w + x + l.ax, d < 2 ? 1 + q.wild * (.5 * Math.sin(2 * e + f) + .35 * Math.sin(3 * e + 2 * f) + .3 * Math.sin(5 * e + 3 * f)) : 0, d);
        }
    }
}

const api = { Blood, GORE, STAY, SOAK };
if (typeof module !== 'undefined' && module.exports) module.exports = api; else root.RagdollBlood = api;
})(typeof globalThis !== 'undefined' ? globalThis : this);
