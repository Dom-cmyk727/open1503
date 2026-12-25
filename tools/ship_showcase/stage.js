// The sea fight of the showcase: ships that shoot, get holes, blow up, break in two and sink, and the pictures of it.
// `Battle` is the new look, `Today` draws the same shots as the game does now (figure_layer.cpp, append_combat_vfx).
'use strict';
const K = require('../ragdoll_showcase/ragdoll.js'), G = require('../ragdoll_showcase/stage.js'), S = require('./ship.js'), { Air } = require('./air.js');
const { TILE, TILE_W, GRAVITY, random, shade } = K, { apply, sub, unitv } = K.vec, { SE, CE, HALF, clamp, smooth, hash, FRESH } = S;
const COLOURS = G.COLOURS, BALL = 1539, MUZZLE = 1580, SAILOR = 713;
const SHOT_MS = 75;

// Ripples for foam and light on the water: a tile of soft noise, 0 .. 1.
const N = 256, NOISE = (() => {
    const o = new Float32Array(N * N);
    for (const [cell, f] of [[16, .4], [8, .3], [4, .3]]) for (let y = 0; y < N; ++y) for (let x = 0; x < N; ++x) {
        const X = x / cell, Y = y / cell * 2, I = Math.floor(X), J = Math.floor(Y), s = smooth(0, 1, X - I), t = smooth(0, 1, Y - J), m = N / cell, h = (i, j) => hash(i % m, j % (2 * m), cell);
        o[y * N + x] += f * ((h(I, J) * (1 - s) + h(I + 1, J) * s) * (1 - t) + (h(I, J + 1) * (1 - s) + h(I + 1, J + 1) * s) * t);
    }
    return o;
})();

class Battle {
    /**
     * `ships`: {kind, side, x, y (tiles), dir, act?, seed?, hp?, sails?: tiles a second}. `view`: {W, H, group, x, y (tiles in the middle)}.
     * `sea(t)` fills a float picture with the water at t seconds.
     */
    constructor(art, ships, view, sea, seed = 1) {
        const { W, H } = view; Object.assign(this, { art, W, H, group: view.group || 0, sea, now: 0, random: random(seed), shots: [], bits: [], drops: [], sparks: [], loose: [], lights: [], waves: [], blasts: [], jets: [], men: [] });
        this.unit = 84 / TILE_W[this.group]; const x = view.x * TILE, y = view.y * TILE;
        this.cx = W / 2 - (y - x) * HALF / this.unit; this.cy = H / 2 - (x + y) * HALF * SE / this.unit;
        this.ships = ships.map((s, i) => {
            const model = Battle.model(art, s.kind, COLOURS[s.side || 0]), ship = new S.Ship(model, { x: s.x * TILE, y: s.y * TILE, dir: s.dir, act: s.act || 0, seed: s.seed || seed * 31 + i });
            return Object.assign(ship, { side16: s.side || 0, hp: s.hp || 9, speed: (s.sails || 0) * TILE, turning: s.turning || 0, smoke: new Air(W, H, 2, 1 / this.unit), guns: new Air(W, H, 2, 1 / this.unit), side: 0, dead: null });
        });
        const n = W * H;
        this.rgb = new Float32Array(3 * n); this.Z = new Float32Array(n); this.foam = new Float32Array(n); this.back = new Float32Array(n); this.sum = new Float32Array(4 * n); this.level = new Float32Array(n);
    }
    static model(art, kind, colour) { const m = art.models || (art.models = new Map()), k = `${kind},${colour}`; if (!m.has(k)) m.set(k, new S.Model(art, kind, colour)); return m.get(k); }
    /** World px0 to {sx, sy, depth}. */
    see(p) { const r = (p[1] - p[0]) * HALF, n = (p[0] + p[1]) * HALF; return [this.cx + r / this.unit, this.cy + (n * SE - p[2] * CE) / this.unit, n * CE + p[2] * SE]; }
    /** Pictures stand on whole pixels, and not all ships turn around their anchor: what bodies must move to match. */
    shift(ship) { const [x, y] = this.see([ship.x, ship.y, 0]); return [Math.round(x) - x + ship.model.spots(0, this.group).ox, Math.round(y) - y]; }
    near(ship) { return (ship.x + ship.y) * HALF; }

    // ------------------------------------------------------------ what happens

    /** A broadside like the game's: 1 .. 4 balls, 75 ms apart; the last of several falls short. */
    fire(from, at, shots = 4) {
        const H = S.heading(from.dir), dx = at.x - from.x, dy = at.y - from.y, s = H[1] * dx + H[4] * dy > 0 ? 1 : -1, ms = G.ballMs(Math.hypot(dx, dy) / TILE), { model } = from;
        for (let i = 0; i < shots; ++i) {
            const X = shots === 1 ? 0 : (-.52 + 1.04 * i / (shots - 1)) * TILE, deck = model.level + 16, short = shots > 1 && i === shots - 1;
            // The shot leaves the nearest cannon that still stands; without one it is fired all the same.
            const guns = model.guns.filter((g, j) => g[1] * s > 0 && !from.lost.has(j)).sort((p, q) => Math.abs(p[0] - X) - Math.abs(q[0] - X)), gun = guns[0] || [X, s * model.beam / 2, deck];
            this.shots.push({ from, at, start: this.now + i * SHOT_MS / 1000, fly: ms / 1000, a: null, body: gun, short, side: s });
        }
    }
    puff(air, p, r, o) { const [x, y] = this.see(p), k = 1 / this.unit; air.puff(x, y, r * k, { ...o, vx: (o.vx || 0) * k, vy: (o.vy || 0) * k }); }
    /** Water thrown up where something falls in. */
    splash(x, y, z, strength) {
        const n = Math.ceil((14 + 90 * strength) * (this.group ? .6 : 1)), r = this.random;
        for (let i = 0; i < n; ++i) { const a = r() * 6.283, q = Math.sqrt(r()), out = (6 + 46 * strength) * r(); this.drops.push({ x: [x + Math.cos(a) * 3 * q, y + Math.sin(a) * 3 * q, z], v: [Math.cos(a) * out, Math.sin(a) * out, (50 + 190 * strength) * (.25 + .75 * Math.pow(r(), .7))], z, size: .6 + 1.1 * r(), late: .12 * r() * strength }); }
        this.waves.push({ x, y, z, t: 0, k: .35 + strength }); this.wash(x, y, z, 5 + 12 * strength, .5 + .5 * strength);
    }
    /** White water around a point, `r` px0 wide. */
    wash(x, y, z, r, f) {
        const [sx, sy] = this.see([x, y, z]), R = r / this.unit, { W, H, foam } = this;
        for (let j = Math.max(0, Math.floor(sy - R / 2)); j <= Math.min(H - 1, sy + R / 2); ++j) for (let i = Math.max(0, Math.floor(sx - R)); i <= Math.min(W - 1, sx + R); ++i) { const d = Math.hypot((i - sx) / R, 2 * (j - sy) / R); if (d < 1) foam[j * W + i] = Math.max(foam[j * W + i], f * (1 - d * d)); }
    }
    splinters(p, out, n, power, wood, level, spread = .8) {
        const r = this.random;
        for (let i = 0; i < n; ++i) {
            const v = unitv([out[0] + (r() - .5) * 2 * spread, out[1] + (r() - .5) * 2 * spread, out[2] + (r() - .25) * 1.5 * spread]), s = power * (.25 + 1.2 * r() * r()), c = r() < .4 || !wood.length ? FRESH.map(q => q * (.75 + .45 * r())) : (q => [q & 255, q >> 8 & 255, q >> 16 & 255])(wood[Math.floor(r() * wood.length)]);
            this.bits.push({ x: p.map(q => q + (r() - .5) * 7), v: v.map(q => q * s), a: unitv([r() - .5, r() - .5, r() - .5]), w: [0, 1, 2].map(() => (r() - .5) * 26), len: 1.3 + 8.5 * r() * r(), c, level, wet: 0, life: 2.5 + 5 * r() });
        }
    }
    embers(p, n, power) { const r = this.random; for (let i = 0; i < n; ++i) { const v = unitv([r() - .5, r() - .5, r() * .9]), s = power * (.3 + r()); this.sparks.push({ x: p.slice(), v: v.map(q => q * s), t: 0, life: .5 + 1.7 * r() * r() }); } }

    hit(shot, p) {
        const { at } = shot;
        if (at.dead) return this.splash(p[0], p[1], at.model.level, .6);
        const h = at.strike(shot.aim), r = this.random;
        for (const c of h.chunks) c.shift = this.shift(at);
        this.loose.push(...h.chunks);
        this.splinters(h.at, h.out, 95 + Math.floor(r() * 40), 260, h.wood, at.model.level);
        // Some go through and out on the other side.
        this.splinters(h.at.map((v, k) => v - h.out[k] * at.model.beam * .8), h.out.map(v => -v), 16, 170, h.wood, at.model.level, .6);
        this.embers(h.at, 14, 130); this.lights.push({ p: h.at.map((v, k) => v + h.out[k] * 6), t: 0, k: 1, r: 30, fade: .07 });
        const s = this.see(h.at), o = this.see(h.at.map((v, k) => v + h.out[k])), vx = (o[0] - s[0]) * this.unit, vy = (o[1] - s[1]) * this.unit;
        this.blasts.push({ t: 0, for: .07, air: at.smoke, p: h.at, r: 8, grow: 130, o: { haze: .85, soot: .15, rough: 1.9, vx: vx * 90, vy: vy * 90 - 20, swell: 15 } }, { t: 0, for: .035, air: at.smoke, p: h.at, r: 6, grow: 120, o: { heat: .85, rough: 1.9, vx: vx * 110, vy: vy * 110, swell: 10 } });
        at.wounds = (at.wounds || []).concat([{ p: shot.aim.p, t: 0, k: .3 + r() * .7 }]);
        if (--at.hp <= 0) at.doom = .12;
    }
    /** The powder goes up: the ship is torn apart in the middle. */
    destroy(ship) {
        ship.dir = ship.facing;
        const { model } = ship, r = this.random, cut = clamp((ship.holes.reduce((s, h) => s + h.c[0], 0) / (ship.holes.length || 1)) * .5, model.aft * .3, model.fore * .3);
        const w = ship.dead = S.wreck(ship, cut, this.group), big = Math.sqrt((model.fore - model.aft) / 270); w.t = 0; w.shift = this.shift(ship);
        w.sea = { splash: (x, y, z, k) => this.splash(x, y, z, k) };
        const at = (X, z) => ship.place([X, 0, model.level + z]), blast = (t, X, z, k) => {
            const p = at(X, z);
            // The powder bursts in many jets; together they make one fireball with billows.
            for (let i = 0; i < 34 * k + 6; ++i) { const v = unitv([r() - .5, r() - .5, (r() - .15) * 1.3]), s = (250 + 720 * r() * r() + 150 * r()) * k; this.jets.push({ t: -t - .05 * r(), for: (.14 + .34 * r()) * k, air: ship.smoke, x: p.slice(), v: v.map(q => q * s), r: (9 + 14 * r()) * k, o: { heat: 1.1 + .8 * r(), soot: .25, swell: 9, rough: 1.3 } }); }
            this.blasts.push({ t: -t, for: t ? .02 : .09, air: ship.smoke, p, r: 12 * k, grow: 230 * k, o: { heat: 1.8, soot: .3, swell: 16, rough: 1.6 }, first: () => {
                this.lights.push({ p: p.map((v, i) => v + (i === 2 ? 14 : 0)), t: 0, k: 2.4 * k, r: 90 * k, fade: .2 }); this.embers(p, Math.round(90 * k), 330 * k);
                this.waves.push({ x: p[0], y: p[1], z: model.level, t: 0, k: 2.2 * k }); this.splinters(p, [0, 0, .5], Math.round(130 * k * (this.group ? .6 : 1)), 330 * k, w.wood, model.level, 1.2);
            } });
        };
        const k = ship.skin(this.group); w.wood = []; for (let i = 0; i < 400; ++i) { const j = Math.floor(r() * k.n); if (Math.abs(k.pos[3 * j] - cut) < 50 && k.pos[3 * j + 2] < model.slice(cut).hi + 8) w.wood.push(k.rgb[j]); }
        this.crew(ship, cut, Math.round(7 * big));
        blast(0, cut, 24 * big, big); blast(.16, cut + 34 * big, 26 * big, .55 * big); blast(.3, cut - 40 * big, 28 * big, .62 * big); blast(.62, cut - 8, 16 * big, .4 * big);
        for (let i = 0; i < 7; ++i) { const a = r() * 6.283, q = ship.place([cut + Math.cos(a) * 26, Math.sin(a) * (model.beam / 2 + 9), model.level]); this.splash(q[0], q[1], model.level, .5 + .6 * r()); }
    }

    /** The crew goes overboard: ragdolls of the soldier deaths, thrown from the deck. */
    crew(ship, cut, n) {
        const { model } = ship, art = this.art.crew, r = this.random; if (!art) return;
        for (let i = 0; i < n; ++i) {
            const X = cut + (r() - .5) * 90, sl = model.slice(X), p = ship.place([X, (sl.a + sl.b) / 2 + (r() - .5) * 20, sl.hi]), dir16 = Math.floor(r() * 8) * 2, ref = dir16 >> 1, colour = COLOURS[ship.side16 || 0], key = `${ref},${this.group},${colour}`, kept = art.bodies || (art.bodies = new Map());
            if (!kept.has(key)) { const first = K.carve(art, SAILOR, 0, 0, 0, ref, colour); kept.set(key, { rig: first.rig, body: this.group ? K.carve(art, SAILOR, 0, 0, this.group, ref, colour, first) : first }); }
            const a = r() * 6.283, out = [Math.cos(a), Math.sin(a), 0], { rig, body } = kept.get(key), fall = new K.Ragdoll(rig, p[0] / TILE, p[1] / TILE, dir16, 'cannon', out, Math.floor(r() * 1e6), () => p[2], .5 + .6 * r()), up = 30 + 110 * r();
            fall.bounce = 0; fall.ground = () => model.level - 3; for (const v of fall.v) v[2] += up;
            this.men.push({ fall, body, level: model.level, t: 0, wet: 0 });
        }
    }
    step(dt) {
        const n = Math.max(1, Math.round(dt * 240)); for (let i = 0; i < n; ++i) this.tick(dt / n);
        for (const s of this.ships) {                   // smoke and fire, once per picture
            if (s.dead) {
                const [x, y] = this.see([s.x, s.y, s.model.level]); s.smoke.surface(x, y + 6 / this.unit, 170 / this.unit);
                this.burn(s, dt);
            } else for (const h of s.wounds || []) { h.t += dt; if (h.t < 3 && h.t > .08) this.puff(s.smoke, s.place(h.p), 3.2, { haze: .3 * h.k * (1 - h.t / 3), vy: -14 }); }
            s.smoke.step(dt); s.guns.step(dt);
        }
    }
    burn(ship, dt) {
        const w = ship.dead, r = this.random, { level } = ship.model;
        for (const h of w.halves) {
            const s = h.side ? 1 : -1, power = (1 - smooth(4.5, 9, w.t)) * smooth(.25, .7, w.t); if (power <= 0) continue;
            for (let i = 0; i < 4; ++i) {
                const sl = ship.model.slice(h.near + s * 6), p = h.at([h.near + s * (2 + 12 * hash(i, h.side, 5)), sl.a + (sl.b - sl.a) * (.15 + .7 * hash(i, h.side, 6)), sl.hi * (.35 + .6 * hash(i, h.side, 7))]);
                if (p[2] < level + 2) continue;
                const f = NOISE[(Math.floor(w.t * 30) * N + i * 37 + h.side * 91) % (N * N)];
                this.puff(ship.smoke, p, 3 + 4 * f, { heat: power * (.55 + .75 * f), soot: .1 * power, vy: -30 }); if (r() < 3 * dt * power) this.embers(p, 1, 70);
            }
        }
        for (const it of w.items) if (it.body.hot && !it.body.wet) this.puff(ship.smoke, it.body.x, 3, { heat: .85 * Math.exp(-w.t * 1.3), soot: .3 * Math.exp(-w.t * .9), vx: 0, vy: 0, rough: .2 });
        // Air comes up from below when the halves are gone.
        for (const h of w.halves) if (h.x[2] < level - 20 && h.x[2] > level - 190) { const a = (r() - .5) * h.far[0] * 1.3; if (r() < 9 * dt) { const q = h.at([h.O[0] + a, 0, 0]); this.wash(q[0] + (r() - .5) * 20, q[1] + (r() - .5) * 20, level, 5 + 11 * r(), .8); if (r() < .4) this.splash(q[0], q[1], level, .06); } }
    }
    tick(dt) {
        this.now += dt;
        for (const s of this.ships) {
            if (s.doom && (s.doom -= dt) <= 0) { s.doom = 0; this.destroy(s); }
            if (s.dead) { const w = s.dead; w.t += dt; for (const it of w.items) it.body.step(dt, w.sea); continue; }
            s.dir = (s.dir + s.turning * dt + 16) % 16; const f = apply(S.heading(s.dir), [1, 0, 0]); s.x += f[0] * s.speed * dt; s.y += f[1] * s.speed * dt;
        }
        for (const q of this.shots) {
            if (this.now < q.start) continue;
            if (!q.a) {
                q.a = q.from.place(q.body);
                if (q.from.dead) { q.done = true; continue; }
                const o = apply(S.heading(q.from.dir), [0, q.side, 0]), s = this.see([0, 0, 0]), e = this.see(o), vx = (e[0] - s[0]) * this.unit, vy = (e[1] - s[1]) * this.unit;
                q.from.side = (o[0] + o[1]) * HALF * q.from.model.beam / 2; q.aim = q.at.aim(q.a[0], q.a[1]);
                q.b = q.at.place(q.short ? [(this.random() - .5) * 120, Math.sign(q.aim.n[1]) * (q.at.model.beam / 2 + 20), q.at.model.level] : q.aim.p);
                this.blasts.push({ t: 0, for: .05, air: q.from.guns, p: q.a.map((v, k) => v + o[k] * 6), r: 5, grow: 90, o: { heat: .8, haze: .3, vx: vx * 330, vy: vy * 330, swell: 10 } }, { t: 0, for: .16, air: q.from.guns, p: q.a.map((v, k) => v + o[k] * 11), r: 7, grow: 50, o: { haze: .62, vx: vx * 190, vy: vy * 190, swell: 8 } });
                this.lights.push({ p: q.a.map((v, k) => v + o[k] * 8), t: 0, k: 1.1, r: 32, fade: .06 }); this.embers(q.a, 5, 90);
            }
            const u = (this.now - q.start) / q.fly; if (!q.short) q.b = q.at.place(q.aim.p);      // the target sails on
            if (u >= 1) { q.done = true; if (q.short) this.splash(q.b[0], q.b[1], q.b[2], 1); else this.hit(q, q.b); continue; }
            const peak = clamp(16 + 4.5 * Math.hypot(q.b[0] - q.a[0], q.b[1] - q.a[1]) / TILE, 18, 52); q.was = q.x; q.x = q.a.map((v, k) => v + (q.b[k] - v) * u + (k === 2 ? peak * 4 * u * (1 - u) / CE * .5 : 0));
        }
        this.shots = this.shots.filter(q => !q.done);
        for (const b of this.blasts) {
            const old = b.t; b.t += dt; if (b.t < 0) continue;
            if (old <= 0 && b.first) { b.first(); b.first = null; }
            if (b.t <= b.for) this.puff(b.air, b.p, b.r + b.grow * b.t, b.o);
        }
        this.blasts = this.blasts.filter(b => b.t <= b.for);
        for (const j of this.jets) { j.t += dt; if (j.t < 0) continue; const air = Math.exp(-5.5 * dt); for (let k = 0; k < 3; ++k) { j.v[k] *= air; j.x[k] += j.v[k] * dt; } if (j.x[2] < -4) j.x[2] = -4; const u = j.t / j.for; if (u < 1) this.puff(j.air, j.x, j.r * (1 - .35 * u), { ...j.o, heat: j.o.heat * (1 - .25 * u), vx: (j.v[1] - j.v[0]) * HALF * .6, vy: ((j.v[0] + j.v[1]) * HALF * SE - j.v[2] * CE) * .6 }); }
        this.jets = this.jets.filter(j => j.t < j.for);
        for (const it of this.loose) it.body.step(dt, this);
        this.loose = this.loose.filter(it => !it.body.over);
        for (const m of this.men) {
            m.t += dt; if (m.wet) { m.wet += dt; continue; }
            m.fall.run(m.t * 1000 + 40); const q = m.fall.poses[Math.min(m.fall.poses.length - 1, Math.floor(m.t * 1000 / K.POSE_MS))].root;
            if (q[2] < m.level + 9) { m.wet = 1e-3; this.splash(q[0], q[1], m.level, .45); }
        }
        this.men = this.men.filter(m => m.wet < 5.5);
        for (const b of this.bits) {
            if (b.wet) { b.wet += dt; continue; }
            b.v[2] -= GRAVITY * dt; const air = Math.exp(-1.1 * dt); for (let k = 0; k < 3; ++k) { b.v[k] *= air; b.x[k] += b.v[k] * dt; }
            const [x, y, z] = b.a, [p, q, r] = b.w; b.a = unitv([x + (q * z - r * y) * dt, y + (r * x - p * z) * dt, z + (p * y - q * x) * dt]);
            if (b.x[2] < b.level) { b.wet = 1e-3; b.x[2] = b.level; b.a[2] = 0; if (b.len > 3.5) this.wash(b.x[0], b.x[1], b.level, 3, .45); }
        }
        this.bits = this.bits.filter(b => b.wet < b.life);
        for (const d of this.drops) { if (d.late > 0) { d.late -= dt; continue; } d.v[2] -= GRAVITY * dt; const air = Math.exp(-1.2 * dt); for (let k = 0; k < 3; ++k) { d.v[k] *= air; d.x[k] += d.v[k] * dt; } if (d.x[2] < d.z) { d.dead = true; if (hash(d.size * 1e6 | 0) < .2) this.wash(d.x[0], d.x[1], d.z, 3, .35); } }
        this.drops = this.drops.filter(d => !d.dead);
        for (const s of this.sparks) { s.t += dt; s.v[2] -= GRAVITY * .45 * dt; const air = Math.exp(-1.6 * dt); for (let k = 0; k < 3; ++k) { s.v[k] *= air; s.x[k] += s.v[k] * dt; } }
        this.sparks = this.sparks.filter(s => s.t < s.life && s.x[2] > -12);
        for (const l of this.lights) l.t += dt; this.lights = this.lights.filter(l => l.t < l.fade * 7);
        for (const w of this.waves) w.t += dt; this.waves = this.waves.filter(w => w.t < 3.2);
    }

    // ------------------------------------------------------------ the picture

    paint(out, dt = 1 / 60) {
        const { W, H, rgb, Z } = this, n = W * H;
        this.sea(this.now, rgb); Z.fill(-1e9); this.water(rgb, dt);
        for (const s of this.ships) if (!s.dead) this.whole(s); else this.parts(s.dead.items, s.dead, s.model.level);
        if (this.loose.length) this.parts(this.loose, null, this.ships[0].model.level);
        for (const m of this.men) this.man(m);
        this.small(rgb); this.shine(rgb);
        const { unit, cy } = this, veil = (mid, most, soft) => q => { const z = Z[q]; return z < -1e7 ? 1 : 1 - most * smooth(mid - 6, mid + soft, SE * (Math.floor(q / W) + .5 - cy) * unit + CE * z); };
        for (const s of this.ships) { s.guns.paint(rgb, veil(this.near(s) + s.side, 1, 6)); s.smoke.paint(rgb, veil(this.near(s), .8, 30)); }
        this.glow(rgb);
        for (let q = 0; q < n; ++q) { const r = rgb[3 * q], g = rgb[3 * q + 1], b = rgb[3 * q + 2]; out[q] = (0xff000000 | (b > 255 ? 255 : b < 0 ? 0 : b) << 16 | (g > 255 ? 255 : g < 0 ? 0 : g) << 8 | (r > 255 ? 255 : r < 0 ? 0 : r)) >>> 0; }
    }
    water(rgb, dt) {
        const { W, H, foam, back, unit } = this;
        // Rings run outwards and tilt the light on the water.
        for (const w of this.waves) {
            const [cx, cy] = this.see([w.x, w.y, w.z]), R = (10 + 62 * w.t * Math.sqrt(w.k)) / unit, wide = (5 + 9 * w.t) * Math.sqrt(w.k) / unit, a = 13 * w.k * Math.exp(-w.t * 1.7) * Math.min(1, w.t * 12), x0 = Math.max(0, Math.floor(cx - R - 3 * wide)), x1 = Math.min(W - 1, cx + R + 3 * wide), y0 = Math.max(0, Math.floor(cy - (R + 3 * wide) / 2)), y1 = Math.min(H - 1, cy + (R + 3 * wide) / 2);
            if (a < .5) continue;
            for (let y = y0; y <= y1; ++y) for (let x = x0; x <= x1; ++x) { const dx = x - cx, dy = 2 * (y - cy), d = Math.sqrt(dx * dx + dy * dy), u = (d - R) / wide; if (u < -3 || u > 3) continue; const v = a * u * Math.exp(-u * u) * 2.3 * ((-dx * .5 + dy * .8) / (d + 1) * .5 + .8) * -1, q = 3 * (y * W + x); rgb[q] += v; rgb[q + 1] += v * 1.05; rgb[q + 2] += v * 1.05; }
        }
        const keep = Math.exp(-dt * .62), sx = Math.floor(this.now * 5);
        for (let y = 1; y < H - 1; ++y) for (let x = 1, q = y * W + 1; x < W - 1; ++x, ++q) {
            const f = foam[q]; back[q] = f || foam[q - 1] || foam[q + 1] ? (f * .94 + .06 / 4 * (foam[q - 1] + foam[q + 1] + foam[q - W] + foam[q + W])) * keep - .0012 : 0; if (back[q] < 0) back[q] = 0;
            if (f > .02) { const m = NOISE[(Math.floor(y * unit) % N) * N + (Math.floor(x * unit) + sx) % N], a = .85 * smooth(.62 - .75 * f, 1.02 - .62 * f, m); if (a > 0) { rgb[3 * q] += (205 - rgb[3 * q]) * a; rgb[3 * q + 1] += (224 - rgb[3 * q + 1]) * a; rgb[3 * q + 2] += (228 - rgb[3 * q + 2]) * a; } }
        }
        foam.set(back);
    }
    /** A ship that still swims: the game's own picture, with its holes. */
    whole(ship) {
        const turned = ship.dir - Math.floor(ship.dir); if (turned > 1e-4 && turned < .9999) return this.between(ship, Math.floor(ship.dir), turned);
        const { W, H, rgb, Z } = this, v = ship.view(ship.facing, this.group), [X, Y] = this.see([ship.x, ship.y, 0]), x0 = Math.round(X) - v.ax, y0 = Math.round(Y) - v.ay, base = this.near(ship) * CE;
        for (let y = Math.max(0, -y0); y < Math.min(v.h, H - y0); ++y) for (let x = Math.max(0, -x0); x < Math.min(v.w, W - x0); ++x) {
            const c = v.px[y * v.w + x]; if (!c) continue;
            const q = (y + y0) * W + x + x0, z = v.depth[y * v.w + x] + base; if (z <= Z[q]) continue;
            Z[q] = z; rgb[3 * q] = c & 255; rgb[3 * q + 1] = c >> 8 & 255; rgb[3 * q + 2] = c >> 16 & 255;
        }
    }
    /** A ship that looks between the pictures `a` and `a + 1`: both are turned to where it looks, and the one gives way to the other. */
    between(ship, a, f) {
        const { W, H, rgb, Z, unit } = this, [X, Y] = this.see([ship.x, ship.y, 0]).map(Math.round), base = this.near(ship) * CE, { model } = ship, ims = model.spots(ship.act, this.group).ims, R = Math.max(...ims.map(i => Math.max(i.ax, i.w - i.ax, i.h - i.ay))) + 8, up = Math.max(...ims.map(i => i.ay)) + 8;
        const x0 = Math.max(0, X - R), x1 = Math.min(W, X + R), y0 = Math.max(0, Y - up), y1 = Math.min(H, Y + R), w = x1 - x0, h = y1 - y0, m = w * h; if (w <= 0 || h <= 0) return;
        const late = smooth(.25, .75, f), share = [1 - late, late], known = [smooth(0, .12, 1 - f), smooth(0, .12, f)];
        // Two layers per picture: ropes and sails move in front of the hull and must not cut gaps into it.
        const pair = [0, 1].map(side => {
            const pic = a + side & 15, v = ship.view(pic, this.group), t = (f - side) * Math.PI / 8, c = Math.cos(t), s = Math.sin(t), n = v.px.length, front = new Float32Array(2 * m).fill(-1e9), sum = new Float32Array(8 * m), best = new Float32Array(2 * m).fill(9), at = new Int32Array(4 * n).fill(-1), deep = new Float32Array(4 * n), off = new Float32Array(4 * n), cloth = new Uint8Array(m), g = S.pictureAxes(pic);
            if (!v.rig) { v.rig = new Uint8Array(n); for (let q = 0; q < n; ++q) if (v.px[q]) { const r = (q % v.w + .5 - v.ax - v.ox) * unit, o = (Math.floor(q / v.w) + .5 - v.ay) * unit, d = v.depth[q], near = SE * o + CE * d; v.rig[q] = model.inHull(r * g.rx + near * g.nx, r * g.ry + near * g.ny, SE * d - CE * o) ? 0 : 1; }
                v.cloth = v.rig.map((k, q) => k && [1, -1, v.w, -v.w, v.w + 1, v.w - 1, 1 - v.w, -1 - v.w].every(e => v.px[q + e]) ? 1 : 0); }
            const slope = (p, q) => { const d = v.depth[q] - v.depth[p]; return Math.abs(d) < 8 ? d / 2 : 0; };
            for (let q = 0; q < n; ++q) {
                if (!v.px[q]) continue;
                const d = v.depth[q], gx = slope(q - 1, q + 1), gy = slope(q - v.w, q + v.w);
                for (let i = 0; i < 4; ++i) {           // four spots for every pixel leave no gaps
                    const ex = i & 1 ? .25 : -.25, ey = i & 2 ? .25 : -.25, r = (q % v.w + .5 + ex - v.ax - v.ox) * unit, o = (Math.floor(q / v.w) + .5 + ey - v.ay) * unit, e = d + gx * ex + gy * ey, near = SE * o + CE * e, z = SE * e - CE * o, n2 = near * c + r * s;
                    const u = X + v.ox + (r * c - near * s) / unit - x0, o2 = Y + (n2 * SE - z * CE) / unit - y0, x = Math.floor(u), y = Math.floor(o2); if (x < 0 || y < 0 || x >= w || y >= h) continue;
                    const p = y * w + x + v.rig[q] * m, l = n2 * CE + z * SE; at[4 * q + i] = p; deep[4 * q + i] = l; off[4 * q + i] = Math.hypot(u - x - .5, o2 - y - .5); if (l > front[p]) front[p] = l;
                }
            }
            for (let i = 0; i < 4 * n; ++i) { const p = at[i]; if (p < 0 || deep[i] < front[p] - 3) continue; ++sum[4 * p + 3]; if (v.cloth[i >> 2]) cloth[p - m] = 1;
                if (off[i] < best[p]) { best[p] = off[i]; const o = v.px[i >> 2]; sum[4 * p] = o & 255; sum[4 * p + 1] = o >> 8 & 255; sum[4 * p + 2] = o >> 16 & 255; } }       // the nearest spot, not the mean: as crisp as the picture itself
            for (let y = 2; y < h - 2; ++y) for (let x = 2; x < w - 2; ++x) {            // a sail that moves off another one opens no slit
                const p = y * w + x; if (sum[4 * (p + m) + 3]) continue;
                for (const e of [1, w, w + 1, w - 1]) { const l = cloth[p - e] === 1 ? p - e : cloth[p - 2 * e] === 1 ? p - 2 * e : 0, k = cloth[p + e] === 1 ? p + e : cloth[p + 2 * e] === 1 ? p + 2 * e : 0; if (!l || !k) continue; const o = front[l + m] < front[k + m] ? l : k; for (let c = 0; c < 4; ++c) sum[4 * (p + m) + c] = sum[4 * (o + m) + c]; front[p + m] = front[o + m]; cloth[p] = 2; break; }
            }
            return { front, sum, cloth };
        });
        const mix = new Float32Array(4 * m), z = new Float32Array(m).fill(-1e9);
        for (let p = 0; p < m; ++p) for (let i = 0; i < 2; ++i) {                   // the hull: what either picture knows of it, the nearer surface first
            const { sum, front } = pair[i], n = sum[4 * p + 3]; if (!n) continue;
            const k = (share[i] + .002) * (pair[1 - i].front[p] > front[p] + 8 ? .03 : 1); for (let c = 0; c < 3; ++c) mix[4 * p + c] += k * sum[4 * p + c]; mix[4 * p + 3] += k; z[p] = Math.max(z[p], front[p]);
        }
        const edge = new Float32Array(m).fill(1);         // an outline that only one picture has comes and goes with that picture
        for (let y = 1; y < h - 1; ++y) for (let x = 1; x < w - 1; ++x) { const p = y * w + x, i = pair[0].sum[4 * p + 3] ? 0 : 1; if (!pair[i].sum[4 * p + 3] || pair[1 - i].sum[4 * p + 3] || known[i] === 1) continue; let k = 0; for (const q of [p - 1, p + 1, p - w, p + w, p - w - 1, p - w + 1, p + w - 1, p + w + 1]) if (pair[1 - i].sum[4 * q + 3]) ++k; if (k < 5) edge[p] = known[i]; }
        for (let p = 0; p < m; ++p) { const k = mix[4 * p + 3]; if (k) { mix[4 * p] /= k; mix[4 * p + 1] /= k; mix[4 * p + 2] /= k; mix[4 * p + 3] = 1; } }
        for (let round = 0; round < 3; ++round) {
            const add = [];
            for (let y = 1; y < h - 1; ++y) for (let x = 1; x < w - 1; ++x) {
                const p = y * w + x; if (mix[4 * p + 3]) continue;
                let k = 0, r = 0, g = 0, b = 0, d = 0; for (const q of [p - 1, p + 1, p - w, p + w, p - w - 1, p - w + 1, p + w - 1, p + w + 1]) if (mix[4 * q + 3]) { ++k; r += mix[4 * q]; g += mix[4 * q + 1]; b += mix[4 * q + 2]; d += z[q]; }
                if (k > 4) add.push([p, r / k, g / k, b / k, d / k]);
            }
            for (const [p, r, g, b, d] of add) { mix[4 * p] = r; mix[4 * p + 1] = g; mix[4 * p + 2] = b; mix[4 * p + 3] = 1; z[p] = d; }
        }
        for (let p = 0; p < m; ++p) {
            const q = (Math.floor(p / w) + y0) * W + p % w + x0, o = 3 * q, hull = mix[4 * p + 3] && z[p] + base > Z[q];
            if (hull) { const k = edge[p]; if (k > .5) Z[q] = z[p] + base; for (let c = 0; c < 3; ++c) rgb[o + c] += (mix[4 * p + c] - rgb[o + c]) * k; }
            let r = 0, g = 0, b = 0, k = 0, d = -1e9;
            for (let i = 0; i < 2; ++i) { const { sum, front, cloth } = pair[i], n = sum[4 * (p + m) + 3]; if (!n || front[p + m] + base <= Z[q] - 1) continue; const s = cloth[p] ? Math.max(share[i], pair[1 - i].cloth[p] ? 0 : known[i]) : share[i] * Math.min(1, n / 2.2); r += s * sum[4 * (p + m)]; g += s * sum[4 * (p + m) + 1]; b += s * sum[4 * (p + m) + 2]; k += s; if (s > .2) d = Math.max(d, front[p + m]); }
            if (!k) continue; if (k > 1) { r /= k; g /= k; b /= k; k = 1; }
            rgb[o] += r - rgb[o] * k; rgb[o + 1] += g - rgb[o + 1] * k; rgb[o + 2] += b - rgb[o + 2] * k; if (d + base > Z[q]) Z[q] = d + base;
        }
    }
    /** Broken pieces: every spot goes where its body is, turned in the light; below the water they fade into it. */
    parts(items, wreck, level) {
        const { W, H, rgb, Z, sum, level: front, unit, foam } = this, OWN = 2.5; let X0 = W, X1 = 0, Y0 = H, Y1 = 0;
        const draw = [];
        for (const it of items) {
            if (it.body.over) continue;
            const m = it.n, sx = it.sx || (it.sx = new Int16Array(m)), sy = it.sy || (it.sy = new Int16Array(m)), dz = it.dz || (it.dz = new Float32Array(m)), { R, O, x } = it.body, [ex, ey] = it.shift || wreck.shift, cx = this.cx + ex, cy = this.cy + ey;
            let a = W, b = -1, c = H, d = -1;
            for (let j = 0; j < m; ++j) {
                const p = it.pos[3 * j] - O[0], q = it.pos[3 * j + 1] - O[1], r = it.pos[3 * j + 2] - O[2], wx = x[0] + R[0] * p + R[1] * q + R[2] * r, wy = x[1] + R[3] * p + R[4] * q + R[5] * r, wz = x[2] + R[6] * p + R[7] * q + R[8] * r, n = (wx + wy) * HALF;
                const u = Math.floor(cx + (wy - wx) * HALF / unit), v = Math.floor(cy + (n * SE - wz * CE) / unit); sx[j] = u; sy[j] = v; dz[j] = n * CE + wz * SE;
                if (u < a) a = u; if (u > b) b = u; if (v < c) c = v; if (v > d) d = v;
            }
            if (b < 0 || d < 0 || a >= W || c >= H) continue;
            X0 = Math.min(X0, a); X1 = Math.max(X1, b); Y0 = Math.min(Y0, c); Y1 = Math.max(Y1, d); draw.push(it);
        }
        if (!draw.length) return;
        X0 = Math.max(1, X0); Y0 = Math.max(1, Y0); X1 = Math.min(W - 2, X1); Y1 = Math.min(H - 2, Y1);
        for (let y = Y0 - 1; y <= Y1 + 1; ++y) { front.fill(-1e9, y * W + X0 - 1, y * W + X1 + 2); sum.fill(0, 4 * (y * W + X0 - 1), 4 * (y * W + X1 + 2)); }
        for (const { n: m, own, sx, sy, dz } of draw) for (let j = 0; j < m; ++j) { const x = sx[j], y = sy[j]; if (x < X0 || y < Y0 || x > X1 || y > Y1) continue; const q = y * W + x, z = dz[j] + (j < own ? OWN : 0); if (z > front[q]) front[q] = z; }
        const t = wreck ? wreck.t : 9, burnt = wreck ? .62 * smooth(0, .45, t) : 0, cut = wreck ? wreck.cut : 0;
        for (const it of draw) {
            const { n: m, own, sx, sy, dz, nor, lit, rgb: c, pos } = it, { R, hot, age } = it.body, glow = hot ? Math.exp(-age * 1.5) * Math.min(1, age * 20) : 0;
            const ax = (R[3] - R[0]) * HALF, bx = (R[4] - R[1]) * HALF, cx = (R[5] - R[2]) * HALF, ay = (R[0] + R[3]) * HALF, by = (R[1] + R[4]) * HALF, cy = (R[2] + R[5]) * HALF;
            for (let j = 0; j < m; ++j) {
                const x = sx[j], y = sy[j]; if (x < X0 || y < Y0 || x > X1 || y > Y1) continue;
                const q = y * W + x; if (dz[j] + (j < own ? OWN : 0) < front[q] - 3.2) continue;
                let r = ax * nor[3 * j] + bx * nor[3 * j + 1] + cx * nor[3 * j + 2], n = ay * nor[3 * j] + by * nor[3 * j + 1] + cy * nor[3 * j + 2], u = R[6] * nor[3 * j] + R[7] * nor[3 * j + 1] + R[8] * nor[3 * j + 2], f = 1;
                const v = c[j]; if (n * CE + u * SE < -.12) { r = -r; n = -n; u = -u; f = (v & 255) > 165 ? .84 : .55; }       // the back of a plank or a sail
                f *= clamp(shade(r, n, u) / lit[j], .5, 1.7); if (burnt) { const d = pos[3 * j] - cut; f *= 1 - burnt * (it.body.samples ? 1 : .4) * Math.exp(-Math.abs(d) / 24); }
                const w = j < own ? 1 : .002, o = 4 * q; sum[o] += w * ((v & 255) * f + 190 * glow); sum[o + 1] += w * ((v >> 8 & 255) * f + 78 * glow); sum[o + 2] += w * ((v >> 16 & 255) * f + 10 * glow); sum[o + 3] += w;
            }
        }
        const deepen = smooth(0, .9, t), around = [-1, 1, -W, W, -W - 1, -W + 1, W - 1, W + 1];
        for (let y = Y0; y <= Y1; ++y) for (let x = X0; x <= X1; ++x) {
            const q = y * W + x; let o = 4 * q, w = sum[o + 3], z = front[q], r, g, b;
            let gap = 0; if (deepen > .02) for (let i = 0; i < 8; ++i) if (front[q + around[i]] > z + 5) ++gap;
            if (gap > 4) {                              // a stretched surface lets one see what lies behind it
                let a = 0; r = g = b = 0; let zz = 0;
                for (const d of around) { const p = q + d, s = sum[4 * p + 3]; if (!s || front[p] <= z + 5) continue; const h = s > .5 ? 1 : .2; a += h; zz += h * front[p]; r += h * sum[4 * p] / s; g += h * sum[4 * p + 1] / s; b += h * sum[4 * p + 2] / s; }
                r /= a; g /= a; b /= a; z = zz / a; w = 1;
            } else if (w < .5) {                        // spots spread when a body turns: close the gaps with their neighbours
                let k = 0, zz = -1e9, a = 0, R2 = 0, G2 = 0, B2 = 0;
                for (const d of around) { const p = q + d, s = sum[4 * p + 3]; if (!s || front[p] < z - 4) continue; const h = (s > .5 ? 1 : .05); ++k; zz = Math.max(zz, front[p]); a += h; R2 += h * sum[4 * p] / s; G2 += h * sum[4 * p + 1] / s; B2 += h * sum[4 * p + 2] / s; }
                if (w ? a > 2.9 : k > 4 && deepen > .02) { r = R2 / a; g = G2 / a; b = B2 / a; if (!w) z = zz - 2; } else if (!w) continue;
            }
            if (r === undefined) { r = sum[o] / w; g = sum[o + 1] / w; b = sum[o + 2] / w; }
            if (z <= Z[q]) continue;
            const s = (y + .5 - this.cy) * unit, up = SE * z - CE * s, h = level - up; let a = 1;
            if (h > 0) { a = 1 - deepen * (1 - .8 * Math.exp(-h / 15)); r *= 1 - .45 * deepen * (1 - a); if (w < .5) a *= deepen; if (a < .02) continue; }      // the ship's bottom comes into view little by little
            if (h > -2.2 && h < 2.2 && hash(x, y, Math.floor(this.now * 9)) < .3) foam[q] = Math.max(foam[q], wreck ? .3 + .5 * Math.exp(-t / 5) : .3);
            Z[q] = h > 6 ? -1e8 : z; o = 3 * q; rgb[o] += (r - rgb[o]) * a; rgb[o + 1] += (g - rgb[o + 1]) * a; rgb[o + 2] += (b - rgb[o + 2]) * a;
        }
    }
    man(m) {
        const { rgb, Z, W, H, unit } = this, at = m.fall.shown(m.t * 1000, 1), im = K.photo(m.body, m.fall, at.index, 0, null).body, [x, y] = m.fall.place(at.pose), p = this.see([x + at.slide[0], y + at.slide[1], m.level - 3]), sink = 9 * smooth(1.5, 5, m.wet), a = 1 - smooth(2, 5, m.wet), x0 = Math.round(p[0]) - im.ax, y0 = Math.round(p[1] - at.slide[2] * CE / unit + sink / unit) - im.ay;
        for (let j = 0; j < im.h; ++j) for (let i = 0; i < im.w; ++i) {
            const v = im.px[j * im.w + i], sx = x0 + i, sy = y0 + j; if (!v || sx < 0 || sy < 0 || sx >= W || sy >= H) continue;
            const q = sy * W + sx, z = p[2] + (p[1] - sy) * unit / CE * SE + 6; if (z < Z[q]) continue;
            Z[q] = Math.max(Z[q], a > .9 ? z : Z[q]); rgb[3 * q] += ((v & 255) - rgb[3 * q]) * a; rgb[3 * q + 1] += ((v >> 8 & 255) - rgb[3 * q + 1]) * a; rgb[3 * q + 2] += ((v >> 16 & 255) - rgb[3 * q + 2]) * a;
        }
    }
    dot(rgb, sx, sy, z, r, g, b, a) { const { W, H, Z } = this, x = Math.floor(sx), y = Math.floor(sy); if (x < 0 || y < 0 || x >= W || y >= H) return; const q = y * W + x; if (Z[q] > z) return; rgb[3 * q] += (r - rgb[3 * q]) * a; rgb[3 * q + 1] += (g - rgb[3 * q + 1]) * a; rgb[3 * q + 2] += (b - rgb[3 * q + 2]) * a; }
    small(rgb) {
        const { unit } = this;
        for (const b of this.bits) {
            const p = this.see(b.x.map((v, k) => v - b.a[k] * b.len)), e = this.see(b.x.map((v, k) => v + b.a[k] * b.len)), n = Math.max(1, Math.ceil(Math.max(Math.abs(e[0] - p[0]), Math.abs(e[1] - p[1])))), a = b.wet ? .85 * (1 - smooth(b.life * .4, b.life, b.wet)) : 1, thick = b.len > 4 && unit < 1.5;
            for (let i = 0; i <= n; ++i) { const u = i / n, x = p[0] + (e[0] - p[0]) * u, y = p[1] + (e[1] - p[1]) * u, z = p[2] + (e[2] - p[2]) * u + 3, f = .75 + .5 * u; this.dot(rgb, x, y, z, b.c[0] * f, b.c[1] * f, b.c[2] * f, a); if (thick) this.dot(rgb, x, y + 1, z, b.c[0] * .55, b.c[1] * .55, b.c[2] * .55, a); }
        }
        for (const d of this.drops) { if (d.late > 0) continue; const [x, y, z] = this.see(d.x), a = .3 + .3 * d.size; this.dot(rgb, x, y, z + 2, 226, 238, 242, a); if (d.size > 1.1 && unit < 1.5) { this.dot(rgb, x + 1, y, z + 2, 214, 230, 236, a * .7); this.dot(rgb, x, y + 1, z + 2, 200, 220, 228, a * .7); } }
        for (const q of this.shots) if (q.x) { const im = this.art.frame(BALL, 4, this.group, 0, 0, 0), [x, y, z] = this.see(q.x); if (q.was) for (let i = 1; i < 14; ++i) { const p = this.see(q.x.map((v, k) => v - (q.x[k] - q.was[k]) * i * .8)); this.dot(rgb, p[0], p[1], z + 4, 214, 210, 204, .3 * (1 - i / 14)); }
            for (let j = 0; j < im.h; ++j) for (let i = 0; i < im.w; ++i) { const v = im.px[j * im.w + i]; if (v) this.dot(rgb, Math.round(x) + i - im.ax, Math.round(y) + j - im.ay, z + 6, v & 255, v >> 8 & 255, v >> 16 & 255, 1); } }
    }
    /** Fire light on hulls, sails and water. */
    shine(rgb) {
        const { W, H, Z, unit } = this;
        for (const l of this.lights) {
            const k = l.k * Math.min(1, l.t * 90 + .3) * Math.exp(-l.t / l.fade); if (k < .02) continue;
            const [cx, cy, cz] = this.see(l.p), R = 3.2 * l.r / unit, near = SE * (cy - this.cy) * unit + CE * cz, r2 = l.r * l.r;
            for (let y = Math.max(0, Math.floor(cy - R)); y <= Math.min(H - 1, cy + R); ++y) for (let x = Math.max(0, Math.floor(cx - R)); x <= Math.min(W - 1, cx + R); ++x) {
                const q = y * W + x, z = Z[q], dx = (x - cx) * unit, dy = (y - cy) * unit; let d, f;
                if (z > -1e8) { const n = SE * (y - this.cy) * unit + CE * z - near, u = SE * z - CE * (y - this.cy) * unit - l.p[2]; d = (dx * dx + n * n + u * u) / r2; f = 1.5; } else { d = (dx * dx + dy * dy * 3) / r2; f = .35 + 1.1 * NOISE[(y * 2 % N) * N + (x + Math.floor(this.now * 40)) % N]; }
                const e = k * f * (1 / (1 + 2.2 * d) - .055); if (e <= 0) continue; const o = 3 * q; rgb[o] += e * (.85 * rgb[o] + 34); rgb[o + 1] += e * (.52 * rgb[o + 1] + 15); rgb[o + 2] += e * (.2 * rgb[o + 2] + 3);
            }
        }
        for (const s of this.sparks) { const u = s.t / s.life, [x, y, z] = this.see(s.x), a = 1 - u * u, p = this.see(s.x.map((v, k) => v - s.v[k] * .012)); this.dot(rgb, x, y, z + 8, 255, 225 - 130 * u, 130 - 110 * u, a); this.dot(rgb, p[0], p[1], z + 8, 255, 150 - 70 * u, 40, a * .5); }
    }
    /** The flash itself blinds for a moment. */
    glow(rgb) {
        const { W, H, unit } = this;
        for (const l of this.lights) {
            const k = l.k * Math.min(1, l.t * 90 + .3) * Math.exp(-l.t / (l.fade * .55)); if (k < .02) continue; const [cx, cy] = this.see(l.p), R = 2.4 * l.r / unit;
            for (let y = Math.max(0, Math.floor(cy - R)); y <= Math.min(H - 1, cy + R); ++y) for (let x = Math.max(0, Math.floor(cx - R)); x <= Math.min(W - 1, cx + R); ++x) { const d = Math.hypot(x - cx, y - cy) / R; if (d >= 1) continue; const e = k * (1 - d) * (1 - d) * (1 - d), o = 3 * (y * W + x); rgb[o] += 190 * e; rgb[o + 1] += 150 * e; rgb[o + 2] += 85 * e; }
        }
    }
}

// ---------------------------------------------------------------- the game as it is now

/** The water plume of figure_layer.cpp (vfx_splashes_), four stages in three zoom steps. */
const PLUME = [0, 1, 2, 3].map(v => [[18 + 5 * v, 26 - 2 * v], [11 + 3 * v, 16 - v], [6 + 2 * v, 9]].map(([w, h]) => {
    const px = new Uint32Array(w * h);
    for (let y = 0; y < h; ++y) for (let x = 0; x < w; ++x) {
        const vy = y / (h - 1), r = Math.abs(2 * x / (w - 1) - 1) / (.22 + .78 * vy * vy), a = Math.trunc(clamp((1 - r * r) * (.45 + .55 * Math.sin(vy * 3.14159)) * (1 - v * .2) * 235, 0, 235));
        if (r <= 1 && a >= 12) px[y * w + x] = (a << 24 | 255 << 16 | 244 << 8 | 224) >>> 0;
    }
    return { w, h, ax: w >> 1, ay: h - 2, px };
}));

/** The same fight drawn as in the game today: sprites for flash, smoke and plume; a beaten ship is simply gone. */
class Today extends Battle {
    constructor(...a) { super(...a); this.events = []; }
    fire(from, at, shots = 4) {
        const f = apply(S.heading(from.dir), [1, 0, 0]), a = [from.x / TILE, from.y / TILE], b = [at.x / TILE, at.y / TILE], d = [b[0] - a[0], b[1] - a[1]]; let s = [-f[1], f[0]]; if (s[0] * d[0] + s[1] * d[1] < 0) s = s.map(v => -v);
        for (let i = 0; i < shots; ++i) {
            const along = shots === 1 ? 0 : -.52 + 1.04 * i / (shots - 1), short = shots > 1 && i === shots - 1, j = (i - 1) * .24, m = [0, 1].map(k => a[k] + f[k] * along + s[k] * .42), aim = [0, 1].map(k => b[k] + (short ? s[k] * .75 + f[k] * .55 : f[k] * j));
            this.events.push({ t: -i * SHOT_MS, from, at, m, s, aim, short, far: Math.hypot(...d), fly: G.ballMs(Math.hypot(...d)) });
        }
    }
    step(dt) {
        this.now += dt;
        for (const e of this.events) {
            const old = e.t; e.t += dt * 1000;
            if (e.sink || e.short || old >= e.fly || e.t < e.fly || e.at.dead) continue;
            if (--e.at.hp <= 0) { e.at.dead = { t: 0 }; [[0, 0, 0], [-.45, .3, 180], [.42, -.25, 360], [.1, .4, 540]].forEach(([x, y, wait]) => this.events.push({ sink: true, t: -wait, m: [e.at.x / TILE + x, e.at.y / TILE + y] })); }
        }
        this.events = this.events.filter(e => e.t < 1600);
        for (const s of this.ships) { if (s.dead) continue; s.dir = (s.dir + s.turning * dt + 16) % 16; const f = apply(S.heading(s.dir), [1, 0, 0]); s.x += f[0] * s.speed * dt; s.y += f[1] * s.speed * dt; }
    }
    put(im, [x, y], lift) {
        const { W, H, rgb } = this, p = this.see([x * TILE, y * TILE, 0]), x0 = Math.round(p[0]) - im.ax, y0 = Math.round(p[1] - lift / this.unit) - im.ay;
        for (let j = 0; j < im.h; ++j) for (let i = 0; i < im.w; ++i) { const v = im.px[j * im.w + i], sx = x0 + i, sy = y0 + j; if (!v || sx < 0 || sy < 0 || sx >= W || sy >= H) continue; const a = (v >>> 24) / 255, q = 3 * (sy * W + sx); rgb[q] += ((v & 255) - rgb[q]) * a; rgb[q + 1] += ((v >> 8 & 255) - rgb[q + 1]) * a; rgb[q + 2] += ((v >> 16 & 255) - rgb[q + 2]) * a; }
    }
    paint(out) {
        const { rgb, group: g, art } = this, last = (a, i) => a[Math.min(a.length - 1, Math.floor(i))], flash = i => last(G.FLASH, i)[g], smoke = i => last(G.SMOKE, i)[g];
        this.sea(this.now, rgb); this.Z.fill(-1e9); for (const s of this.ships) if (!s.dead) this.whole(s);
        for (const e of this.events) {
            const t = e.t; if (t < 0) continue;
            if (e.sink) { if (t < 320) this.put(flash(t / 110), e.m, 14 + t * .04); if (t < 820) this.put(smoke(t / 210), e.m, 16 + t * .055); if (t < 520) this.put(last(PLUME, t / 135)[g], e.m, 0); continue; }
            const peak = clamp(16 + e.far * 4.5, 18, 52), at = u => [0, 1].map(k => e.m[k] + (e.aim[k] - e.m[k]) * u), arc = u => 14 * (1 - u) + 12 * u + peak * 4 * u * (1 - u);
            if (t < 220) { const n = art.kinds[MUZZLE].sets[0].fpf; this.put(art.frame(MUZZLE, 0, g, 0, Math.min(n - 1, Math.floor(t * n / 220)), 0), e.m, 14); this.put(flash(t / 75), e.m, 14); }
            if (t < 640) { const u = t / 640; this.put(smoke(t / 165), e.m.map((v, k) => v + e.s[k] * .45 * u), 14 + 20 * u); }
            if (t <= e.fly) { const u = t / e.fly; if (u > .14) this.put(G.TRAIL[g], at(u - .12), arc(u - .12)); this.put(art.frame(BALL, 4, g, 0, 0, 0), at(u), arc(u)); continue; }
            const i = t - e.fly;
            if (e.short) { if (i < 520) this.put(last(PLUME, i / 135)[g], e.aim, 0); continue; }
            if (i < 240) this.put(flash(i / 85), e.aim, 14); if (i < 540) this.put(smoke(i / 140), e.aim, 14 + 22 * i / 540);
        }
        for (let q = 0; q < this.W * this.H; ++q) out[q] = (0xff000000 | rgb[3 * q + 2] << 16 | rgb[3 * q + 1] << 8 | rgb[3 * q]) >>> 0;
    }
}

module.exports = { Battle, Today, COLOURS, SHOT_MS };
