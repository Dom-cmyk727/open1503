// The showcase's battlefield (page and film share it): soldiers, shots and timings as the game plays them, and on every
// death either today's animation or the ragdoll. Numbers are the game's own: compute_land_combat_stats
// (enhanced_gameplay.cpp), append_combat_vfx and ensure_combat_vfx_sprites (figure_layer.cpp).
'use strict';
(function (root) {
const K = typeof require === 'undefined' ? root.RagdollKit : require('./ragdoll.js'), B = typeof require === 'undefined' ? root.RagdollBlood : require('./blood.js');

const IDLE = 0, WALK = 4, ATTACK = 12, DIE = 17, BALL = 1539, MUZZLE = 1580, ARROW = 1586;      // ball and arrow only have WALK pictures
const STEP = 1000 / 240;                    // ms: worlds stepped alike play alike, so prepare() knows every death
const GONE = 5000, FADE = 450;              // the game takes a dead soldier away after 5 s; the ragdoll fades out at the end
const COLOURS = [[0, 187, 255], [255, 68, 0], [255, 244, 10], [0, 255, 176]];
// reach in tiles, ms between blows, damage, hit points; `hit` = how a kill throws the victim; `beat` = when a blow lands in the swing
const UNITS = {
    700: { name: 'Pikeman', reach: .75, every: 1500, dmg: 40, hp: 500, hit: 'melee', beat: 540 },
    701: { name: 'Archer', reach: 8, every: 1400, dmg: 70, hp: 520, hit: 'ranged' },
    702: { name: 'Lancer', reach: .875, every: 2500, dmg: 170, hp: 1050, hit: 'melee', beat: 360 },
    703: { name: 'Musketeer', reach: .75, every: 1700, dmg: 140, hp: 1500, hit: 'melee', beat: 540 },
    704: { name: 'Swordsman', reach: .875, every: 1300, dmg: 80, hp: 900, hit: 'melee', beat: 330 },
    708: { name: 'Marksman', reach: 7, every: 3000, dmg: 200, hp: 700, hit: 'ranged' },
    709: { name: 'Crossbowman', reach: 8, every: 1300, dmg: 90, hp: 600, hit: 'ranged' },
    710: { name: 'Field cannon', reach: 9, every: 4000, dmg: 400, hp: 1500, hit: 'cannon', splash: 1.5 },
    713: { name: 'Gun crew', reach: .875, every: 1500, dmg: 30, hp: 500, hit: 'melee', beat: 480 },
};
const DRAW_MS = 240, ARROW_MS = 380;
const SPOT = [1.5, 1.5];                    // where on the landscape pictures (tiles from their middle) the scenes stand: open in all 4 views
const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v));
const ballMs = d => clamp(230 + d * 40, 240, 560);
const facing = (dx, dy) => Math.round(Math.atan2(dy, -dx) / (Math.PI / 8)) & 15;       // forward = (-cos a, sin a)

// ---------------------------------------------------------------- who does what

class World {
    /** `units`: {kind, side, x, y, dir?, act?, hp?, still?}; positions in tiles around the middle of the picture. `power` scales damage. */
    constructor(art, units, seed = 1, power = 1) {
        this.art = art; this.now = 0; this.power = power; this.random = K.random(seed); this.shots = []; this.seed = seed;
        this.men = units.map((u, id) => ({ dir: 0, act: IDLE, hp: UNITS[u.kind].hp, vx: 0, vy: 0, ...u, id, since: -Math.floor(this.random() * 2000), cool: this.random() * 500, dead: null }));
    }
    /** `man` dies now; the picture shows it when the blow or shot lands, `wait` ms later. (px, py) = where the push comes from. */
    kill(man, hit, wait, px, py) {
        if (man.dead) return;
        let dx = man.x - px, dy = man.y - py;
        if (Math.hypot(dx, dy) < .05) { dx = 1; dy = 0; }
        man.dead = { t: this.now, lands: this.now + wait, hit, dir: [dx, dy], seed: this.seed * 1000 + man.id };
    }
    hurt(man, by, dmg, wait, px, py) {
        man.hp -= dmg * this.power;
        if (man.hp <= 0) this.kill(man, UNITS[by.kind].hit, wait, px, py);
    }
    /** `man` strikes or shoots at `foe`; damage counts at once, as in the game. */
    strike(man, foe) {
        const u = UNITS[man.kind], dx = foe.x - man.x, dy = foe.y - man.y, d = Math.hypot(dx, dy);
        man.dir = facing(dx, dy); man.act = ATTACK; man.since = this.now; man.cool = u.every * (.9 + .2 * this.random());
        if (u.hit === 'melee') return this.hurt(foe, man, u.dmg, u.beat, man.x, man.y);
        const wait = u.hit === 'cannon' ? ballMs(d) : DRAW_MS + ARROW_MS, short = u.hit === 'cannon' ? .24 : 0;       // the game's balls land a little short
        const to = [foe.x + foe.vx * wait - dx / d * short, foe.y + foe.vy * wait - dy / d * short];
        this.shots.push({ t: this.now, ball: u.hit === 'cannon', from: [man.x, man.y], to, dir: man.dir });
        this.hurt(foe, man, u.dmg, wait, man.x, man.y);
        if (u.splash) for (const o of this.men) {
            const r = Math.hypot(o.x - to[0], o.y - to[1]);
            // Bystanders fly away from where the ball lands, a little along its way.
            if (o !== foe && !o.dead && o.side !== man.side && r < u.splash) this.hurt(o, man, u.dmg * (1 - .6 * r / u.splash), wait, to[0] - dx / d * .4, to[1] - dy / d * .4);
        }
    }
    step(ms) {
        this.now += ms;
        for (const m of this.men) {
            if (m.dead) { if (this.now < m.dead.lands) { m.x += m.vx * ms; m.y += m.vy * ms; } continue; }
            m.cool -= ms;
            const set = this.art.kinds[m.kind].sets[ATTACK];
            if (m.act === ATTACK && !m.loop && this.now - m.since >= set.fpf * set.ms) { m.act = IDLE; m.since = this.now; }
            if (m.path) { m.x += m.vx * ms; m.y += m.vy * ms; }
            if (m.cue !== undefined && this.now >= m.cue) { m.cue = undefined; this.strike(m, this.men.find(o => o.side !== m.side)); }
            if (m.still) continue;
            let foe = null, d = 1e9;
            for (const o of this.men) if (!o.dead && o.side !== m.side) { const l = Math.hypot(o.x - m.x, o.y - m.y) * (o === m.foe ? .7 : 1); if (l < d) { d = l; foe = o; } }
            m.foe = foe; m.vx = m.vy = 0;
            if (!foe) { if (m.act === WALK) { m.act = IDLE; m.since = this.now; } continue; }
            d = Math.hypot(foe.x - m.x, foe.y - m.y);
            const u = UNITS[m.kind];
            if (d <= u.reach) {
                if (m.act === WALK) { m.act = IDLE; m.since = this.now; }
                if (m.cool <= 0) this.strike(m, foe);
            } else if (m.act !== ATTACK) {
                let vx = (foe.x - m.x) / d, vy = (foe.y - m.y) / d;
                for (const o of this.men) if (o !== m && !o.dead) { const l = Math.hypot(m.x - o.x, m.y - o.y) || .01; if (l < .7) { vx += (m.x - o.x) / l * (.7 - l) * 4; vy += (m.y - o.y) / l * (.7 - l) * 4; } }
                const l = Math.hypot(vx, vy) || 1, speed = u.hit === 'cannon' ? .0004 : .0011;
                m.vx = vx / l * speed; m.vy = vy / l * speed; m.x += m.vx * ms; m.y += m.vy * ms;
                m.dir = facing(foe.x - m.x, foe.y - m.y);
                if (m.act !== WALK) { m.act = WALK; m.since = this.now; }
            }
        }
        this.shots = this.shots.filter(s => this.now - s.t < 1300);
    }
}

// ---------------------------------------------------------------- how it looks

/** The game's procedural puffs: ensure_combat_vfx_sprites, `make_circle`. */
function circle(radius, shade) {
    const r = Math.max(2, radius), w = 2 * r + 3, px = new Uint32Array(w * w);
    for (let y = 0; y < w; ++y) for (let x = 0; x < w; ++x) {
        const nx = (x - r - 1) / r, ny = (y - r - 1) / r, d = Math.hypot(nx, ny);
        const c = d <= 1 ? shade(nx, ny, d).map(Math.trunc) : [0, 0, 0, 0];
        px[y * w + x] = (c[3] << 24 | c[2] << 16 | c[1] << 8 | c[0]) >>> 0;
    }
    return { w, h: w, ax: r + 1, ay: r + 1, px };
}
const TRAIL = [5, 3, 2].map(r => circle(Math.max(2, r - 1), (x, y, d) => [212, 208, 202, clamp((1 - d) * .55, 0, 1) * 180]));
const FLASH = [0, 1, 2].map(v => [11 + v * 3, 7 + v * 2, 4 + v].map(r => circle(r, (x, y, d) => {
    const spike = .72 + .28 * Math.cos(Math.atan2(y, x) * 6 + v * 1.1), t = d / spike, fade = [1, .85, .55][v];
    return d > spike ? [0, 0, 0, 0] : t < .38 ? [255, 250, 210, 245 * fade] : t < .72 ? [255, 166, 48, 225 * fade] : [224, 72, 24, clamp((1 - t) / .28, 0, 1) * 195 * fade];
})));
const SMOKE = [0, 1, 2, 3].map(v => [9 + v * 4, 6 + v * 2, 3 + v].map(r => circle(r, (x, y, d) => {
    const lum = 192 - v * 14 - y * 22, billow = .78 + .22 * Math.sin(x * 5 + v) * Math.cos(y * 5 - v);
    return [lum, lum, Math.min(255, lum + 6), clamp((1 - d) * billow, 0, 1) * (1 - v * .22) * 215];
})));

class Stage {
    /** `ground[rot][group]` = pictures of the empty landscape, {w, h, px}, all with the same tile in the middle. */
    constructor(art, ground) { this.art = art; this.ground = ground; this.falls = new Map(); }

    /** Forgets the bodies of the last scene. */
    clear() { this.falls.clear(); }

    frameOf(man, t) { const s = this.art.kinds[man.kind].sets[man.act]; return Math.floor(Math.max(0, t - man.since) / s.ms) % s.fpf; }

    /**
     * The body and the fall of a dead soldier, made once: the 8 pictures of the frame he is hit in, carved; the picture
     * on screen decides what the body must match. Other view turns and zoom steps follow the first body's skeleton.
     * `blood` adds his blood, `gore`, and the `pieces` he comes apart into; the fall is the same without it.
     */
    fallOf(man, rot, group, blood) {
        const id = `${man.kind},${man.dead.seed},${man.id}`;
        let f = this.falls.get(id);
        if (!f) this.falls.set(id, f = { bodies: new Map(), pieces: new Map(), photos: new Map(), i: this.frameOf(man, man.dead.lands), first: null, fall: null });
        const ref = (man.dir + 4 * rot >> 1) & 7, key = rot * 4 + group;
        if (!f.bodies.has(key)) {
            if (!f.first) f.first = K.carve(this.art, man.kind, man.act, f.i, 0, ref, COLOURS[man.side]);
            f.bodies.set(key, !group && f.first.ref === ref ? f.first : K.carve(this.art, man.kind, man.act, f.i, group, ref, COLOURS[man.side], f.first));
        }
        // `& 14`: he falls from the direction he is drawn in, and there are only 8 pictures for the 16 directions.
        if (!f.fall) f.fall = K.Ragdoll.aim(f.first.rig, man.x, man.y, man.dir & 14, man.dead.hit, man.dead.dir, man.dead.seed);
        const out = { fall: f.fall, photos: f.photos, i: f.i, ref, body: f.bodies.get(key), key };
        if (!blood) return out;
        if (!f.gore) f.gore = new B.Blood(f.fall, f.first, man.dead.hit, man.dead.seed);
        if (!f.pieces.has(key)) f.pieces.set(key, f.gore.pieces(out.body));
        return { ...out, gore: f.gore, pieces: f.pieces.get(key) };
    }

    /** Makes the bodies and falls of a world in advance: plays a copy of it to the end and returns one job per death. */
    prepare(world, ms, view, blood) {
        const jobs = [];
        while (world.now < ms) world.step(STEP);
        for (const m of world.men) if (m.dead && m.kind !== 710) jobs.push(() => this.fallOf(m, view.rot, view.group, blood));
        return jobs;
    }

    /**
     * Paints `world` into `px` (Uint32 RGBA, W x H). view = {rot, group, x, y}: quarter turns, zoom step, tile in the
     * middle. `ragdoll` false = the game as it is today. `every` = poses per new picture (4 = 30 Hz, as planned for the game).
     * `blood` = the second option; it needs the ragdolls.
     */
    paint(px, W, H, world, view, ragdoll, every = 4, blood = false) {
        const { rot, group } = view, tw = K.TILE_W[group], s = tw / 84, now = world.now, list = [], puddles = [], ground = this.ground[rot][group];
        const spot = (x, y, lift) => { const [vx, vy] = K.turnView(x - (view.x || 0), y - (view.y || 0), rot); return [W / 2 + (vy - vx) * tw / 2, H / 2 + (vx + vy) * tw / 4 - lift * s, vx + vy]; };
        const put = (x, y, lift, body, shadow, alpha = 1, over = 0, to = list) => {
            const [sx, sy, z] = spot(x, y, lift);
            to.push({ sx: Math.round(sx), sy: Math.round(sy), z: z + over, body, shadow, alpha });
        };
        const [mx, my] = K.turnView(-(view.x || 0) - SPOT[0], -(view.y || 0) - SPOT[1], rot);
        const gx = Math.round((ground.w - W) / 2 - (my - mx) * tw / 2), gy = Math.round((ground.h - H) / 2 - (mx + my) * tw / 4);
        for (let y = 0; y < H; ++y) {
            const r = clamp(y + gy, 0, ground.h - 1) * ground.w, l = Math.max(0, gx), e = Math.min(ground.w, gx + W);
            if (e > l) px.set(ground.px.subarray(r + l, r + e), y * W + l - gx);
        }
        for (const m of world.men) {
            const machine = m.kind === 710, falls = ragdoll && !machine, f = m.dead && now >= (falls ? m.dead.lands : m.dead.t);
            const side = COLOURS[m.side], look = (m.dir + 4 * rot >> 1) & 7;
            if (!f) {
                const i = this.frameOf(m, now);
                put(m.x, m.y, 0, this.art.frame(m.kind, m.act, group, look, i, side), this.art.kinds[m.kind].sets[m.act].shadow && this.art.frame(m.kind, m.act, group, look, i, 0, true));
                continue;
            }
            const gone = now - m.dead.t, bleeds = blood && falls && now < m.dead.lands + B.STAY;
            if (gone > GONE && !bleeds) continue;
            if (!falls) {
                const set = this.art.kinds[m.kind].sets[DIE], i = Math.min(set.fpf - 1, Math.floor(gone / set.ms));
                put(m.x, m.y, 0, this.art.frame(m.kind, DIE, group, look, i, side), set.shadow && this.art.frame(m.kind, DIE, group, look, i, 0, true));
                continue;
            }
            const { fall, photos, i, ref, body, key, gore, pieces } = this.fallOf(m, rot, group, blood), ms = now - m.dead.lands, fade = clamp((GONE - gone) / FADE, 0, 1);
            if (gore) put(m.x, m.y, 0, gore.puddle(ms, rot, group, every), null, clamp((B.STAY - ms) / B.SOAK, 0, 1), 0, puddles);
            if (gone > GONE) continue;
            // His first picture stays the game's own, unhurt and in one piece; the blood starts with the next.
            const hurt = gore && fall.shown(ms, every).index > 0, parts = hurt ? pieces.map((piece, n) => [piece, n ? gore.limbs[n - 1] : fall]).filter(([piece]) => piece.n) : [[body, fall]];         // far off, a hand can be too small to see
            parts.forEach(([piece, fall], n) => {
                const at = fall.shown(ms, every), id = hurt ? `${key},${n}` : key;
                let p = photos.get(id);
                if (!p || p.index !== at.index) photos.set(id, p = { index: at.index, ...(hurt ? gore.photo(piece, fall, at.index, rot) : K.photo(piece, fall, at.index, rot, this.art.frame(m.kind, m.act, group, ref, i, 0, true))) });
                const [x, y] = fall.place(at.pose);
                put((x + at.slide[0]) / K.TILE, (y + at.slide[1]) / K.TILE, at.slide[2] * K.UP, p.body, p.shadow, fade);
            });
            if (gore) for (const [a, b, r, c] of gore.flying(ms)) {
                const [x, y, z] = spot(a[0] / K.TILE, a[1] / K.TILE, a[2] * K.UP), [tx, ty] = spot(b[0] / K.TILE, b[1] / K.TILE, b[2] * K.UP);
                list.push({ z, drop: [x, y, tx, ty, r * s, c], alpha: fade });
            }
        }
        for (const shot of world.shots) {
            const age = now - shot.t, [fx, fy] = shot.from, [tx, ty] = shot.to, d = Math.hypot(tx - fx, ty - fy), look = (shot.dir + 4 * rot) & 15;
            const fx3 = (img, x, y, lift) => put(x, y, lift, img, null, 1, 50);
            if (!shot.ball) {
                const u = (age - DRAW_MS) / ARROW_MS, set = this.art.kinds[ARROW].sets[WALK];
                if (u >= 0 && u <= 1) fx3(this.art.frame(ARROW, WALK, group, Math.floor(look * set.facings / 16), 0, 0), fx + (tx - fx) * u, fy + (ty - fy) * u, 14 + 40 * u * (1 - u));
                continue;
            }
            const flight = ballMs(d), peak = clamp(16 + d * 4.5, 18, 52), a = shot.dir * Math.PI / 8;
            if (age < 220) {
                const set = this.art.kinds[MUZZLE].sets[IDLE], n = set.facings * set.fpf, i = Math.min(n - 1, Math.floor(age * n / 220));
                fx3(this.art.frame(MUZZLE, IDLE, group, Math.floor(i / set.fpf), i % set.fpf, 0), fx, fy, 30);
                fx3(FLASH[Math.min(2, Math.floor(age / 75))][group], fx, fy, 30);
            }
            if (age < 640) { const u = age / 640; fx3(SMOKE[Math.min(3, Math.floor(age / 165))][group], fx - Math.sin(a) * .45 * u, fy - Math.cos(a) * .45 * u, 30 + 20 * u); }
            const arc = u => 30 * (1 - u) + 12 * u + peak * 4 * u * (1 - u);
            if (age <= flight) {
                const u = age / flight, set = this.art.kinds[BALL].sets[WALK], n = set.facings * set.fpf, i = Math.floor(age / 60) % n;
                if (u > .14) fx3(TRAIL[group], fx + (tx - fx) * (u - .12), fy + (ty - fy) * (u - .12), arc(u - .12));
                fx3(this.art.frame(BALL, WALK, group, Math.floor(i / set.fpf), i % set.fpf, 0), fx + (tx - fx) * u, fy + (ty - fy) * u, arc(u));
            } else {
                const t = age - flight;
                if (t < 540) fx3(SMOKE[Math.min(3, Math.floor(t / 140))][group], tx, ty, 14 + 22 * t / 540);
                if (t < 240) fx3(FLASH[Math.min(2, Math.floor(t / 85))][group], tx, ty, 14);
            }
        }
        const blit = (img, x, y, alpha, dark) => {
            for (let r = Math.max(0, img.ay - y), re = Math.min(img.h, H + img.ay - y); r < re; ++r) for (let c = Math.max(0, img.ax - x), ce = Math.min(img.w, W + img.ax - x); c < ce; ++c) {
                const v = img.px[r * img.w + c], a = (v >>> 24) / 255 * alpha;
                if (!a) continue;
                const q = (y - img.ay + r) * W + x - img.ax + c, o = px[q];
                if (dark) { const k = 1 - K.SHADOW * a; px[q] = (0xff000000 | (o >> 16 & 255) * k << 16 | (o >> 8 & 255) * k << 8 | (o & 255) * k) >>> 0; continue; }
                px[q] = a === 1 ? v : (0xff000000 | (o >> 16 & 255) * (1 - a) + (v >> 16 & 255) * a << 16 | (o >> 8 & 255) * (1 - a) + (v >> 8 & 255) * a << 8 | (o & 255) * (1 - a) + (v & 255) * a) >>> 0;
            }
        };
        /** A drop on its way from (tx, ty) to (x, y): as much colour as it covers of each pixel. */
        const streak = (x, y, tx, ty, r, c, alpha) => {
            const dx = tx - x, dy = ty - y, l = dx * dx + dy * dy || 1, e = r + 1, strong = Math.min(1, 2 * r) * alpha;
            for (let q = Math.max(0, Math.floor(Math.min(y, ty) - e)); q <= Math.min(H - 1, Math.max(y, ty) + e); ++q) for (let p = Math.max(0, Math.floor(Math.min(x, tx) - e)); p <= Math.min(W - 1, Math.max(x, tx) + e); ++p) {
                const u = clamp(((p + .5 - x) * dx + (q + .5 - y) * dy) / l, 0, 1), a = clamp(Math.max(r, .5) + .5 - Math.hypot(p + .5 - x - u * dx, q + .5 - y - u * dy), 0, 1) * strong, o = px[q * W + p];
                if (a) px[q * W + p] = (0xff000000 | (o >> 16 & 255) * (1 - a) + (c >> 16 & 255) * a << 16 | (o >> 8 & 255) * (1 - a) + (c >> 8 & 255) * a << 8 | (o & 255) * (1 - a) + (c & 255) * a) >>> 0;
            }
        };
        list.sort((p, q) => p.z - q.z);
        for (const p of puddles) blit(p.body, p.sx, p.sy, p.alpha, false);
        for (const p of list) if (p.shadow) blit(p.shadow, p.sx, p.sy, p.alpha, true);
        for (const p of list) if (p.drop) streak(...p.drop, p.alpha); else blit(p.body, p.sx, p.sy, p.alpha, false);
    }
}

// ---------------------------------------------------------------- what is played

/**
 * One attacker (`by`: a kind of UNITS) against one victim in the middle. `from` = the side the attacker stands on
 * (0..15, as dir16), `dir` = where the victim looks, `pose` = 'stands' | 'walks' | 'fights'. One blow, 0.9 s in, kills.
 * Shooters stand `away` tiles off.
 */
function duel(art, by, victim, pose, from, dir, seed = 1, away = UNITS[by].hit === 'cannon' ? 5.6 : 4.6) {
    const u = UNITS[by], a = from * Math.PI / 8, d = u.hit === 'melee' ? u.reach * .97 : away, x = -Math.cos(a) * d, y = Math.sin(a) * d;
    const w = new World(art, [
        { kind: by, side: 1, x, y, dir: facing(-x, -y), still: true, cue: 900 },
        { kind: victim, side: 0, x: 0, y: 0, dir, hp: 1, still: true, act: { stands: IDLE, walks: WALK, fights: ATTACK }[pose], loop: pose === 'fights' },
    ], seed);
    if (pose === 'walks') { const m = w.men[1], b = dir * Math.PI / 8; m.vx = -Math.cos(b) * .0011; m.vy = Math.sin(b) * .0011; m.path = true; m.x = -m.vx * 1200; m.y = -m.vy * 1200; }
    return w;
}

/** A field cannon fires into a loose company of `kinds` that looks at it from direction `from`. */
function volley(art, from, kinds, seed = 1) {
    const rnd = K.random(seed), a = from * Math.PI / 8, x = -Math.cos(a), y = Math.sin(a);
    const men = [{ kind: 710, side: 1, x: x * 6, y: y * 6, dir: facing(-x, -y), still: true, cue: 900 }];
    kinds.forEach((kind, i) => {        // the first man in the middle, the others in rings around him
        const ring = i ? 1 + Math.floor((i - 1) / 6) : 0, w = i * 2.4 + ring * .5, r = ring * .85 + (i ? (rnd() - .5) * .25 : 0);
        men.push({ kind, side: 0, x: Math.cos(w) * r, y: Math.sin(w) * r, dir: facing(x, y) + Math.round(rnd() * 2 - 1) & 15, hp: 1, still: true });
    });
    return new World(art, men, seed);
}

/** Two companies meet: `n` front-line men a side, shooters behind them, a cannon each. */
function battle(art, seed = 1, n = 7) {
    const rnd = K.random(seed), men = [], front = [704, 700, 703, 702], back = [701, 709, 708];
    for (const side of [0, 1]) {
        const s = side ? 1 : -1, add = (kind, off, row) => men.push({ kind, side, x: s * row * .7 + off * .72 + (rnd() - .5) * .3, y: -s * row * .7 + off * .72 + (rnd() - .5) * .3, dir: side ? 2 : 10 });
        for (let i = 0; i < n; ++i) add(front[Math.floor(rnd() * front.length)], i - (n - 1) / 2, 3.2);
        for (let i = 0; i < n - 2; ++i) add(back[i % back.length], i - (n - 3) / 2, 4.6);
        add(710, 0, 6);
    }
    return new World(art, men, seed, 4);
}

const api = { World, Stage, UNITS, COLOURS, STEP, IDLE, WALK, ATTACK, facing, duel, volley, battle, circle, ballMs, TRAIL, FLASH, SMOKE };
if (typeof module !== 'undefined' && module.exports) module.exports = api; else root.RagdollStage = api;
})(typeof globalThis !== 'undefined' ? globalThis : this);
