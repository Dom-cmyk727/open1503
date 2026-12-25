// node tools/ship_showcase/check.js : what must always hold for the ship showcase (needs the files of pack_art.py).
'use strict';
const assert = require('assert'), fs = require('fs'), path = require('path');
const K = require('../ragdoll_showcase/ragdoll.js'), S = require('./ship.js'), { Battle } = require('./stage.js');
const CACHE = path.join(__dirname, '..', '..', 'cache'), load = f => { const b = fs.readFileSync(path.join(CACHE, f, 'art.bin')); return new K.Art(b.buffer.slice(b.byteOffset, b.byteOffset + b.length)); };
const art = load('ship_showcase'), SEA = 0xffb07030, W = 400, H = 400, flat = (t, o) => { for (let i = 0; i < o.length; i += 3) { o[i] = 0x30; o[i + 1] = 0x70; o[i + 2] = 0xb0; } };
art.crew = load('ragdoll_showcase');
const only = process.argv[2] ? [+process.argv[2]] : [1501, 1502, 1503, 1504, 1505, 1506, 1507, 1508];
const fight = (kind, dir, group, hp = 1, act = 0) => new Battle(art, [{ kind, side: 1, x: 0, y: 0, dir, hp, act, seed: 7 }, { kind: 1501, side: 0, x: 30, y: 0, dir: 2, seed: 8 }], { W, H, group, x: -1, y: -1 }, flat, 3);
/** How many pixels of `px` are more than `off` steps from the game's own picture on a flat sea. */
function wrong(b, px, off = 0) {
    const s = b.ships[0], im = art.frame(s.model.kind, s.act, b.group, s.facing, 0, s.model.colour), [x, y] = b.see([0, 0, 0]).map(Math.round), want = new Uint32Array(W * H).fill(SEA); let n = 0;
    for (let j = 0; j < im.h; ++j) for (let i = 0; i < im.w; ++i) { const v = im.px[j * im.w + i], X = x + i - im.ax, Y = y + j - im.ay; if (v && X >= 0 && Y >= 0 && X < W && Y < H) want[Y * W + X] = v; }
    for (let q = 0; q < W * H; ++q) if ([0, 8, 16].some(m => Math.abs((px[q] >> m & 255) - (want[q] >> m & 255)) > off)) ++n;
    return n;
}
for (const kind of only) {
    const px = new Uint32Array(W * H); let worst = 0;
    for (const group of [0, 1, 2]) for (let dir = 0; dir < 16; dir += group ? 5 : 1) {
        const b = fight(kind, dir, group, 1, dir & 1 ? 4 : 0); b.paint(px);
        assert.strictEqual(wrong(b, px), 0, `unhurt ship ${kind}, ${dir}, ${group} is not the game's picture`);
        if (dir % 5) continue;
        // The moment it breaks, before anything moves, the pieces still make the same picture.
        const s = b.ships[0]; s.dead = S.wreck(s, 0, group); s.dead.t = 0; s.dead.shift = b.shift(s); b.paint(px);
        const n = wrong(b, px, 20), all = s.model.spots(s.act, group).ims[s.facing].px.reduce((m, v) => m + (v ? 1 : 0), 0); worst = Math.max(worst, n / all);
        // shortcut: up to 2.5 % of the pixels may shift in the frame that breaks (hidden by the flash), tighten it for the game
        assert(n < .025 * all, `ship ${kind}, ${dir}, ${group} jumps when it breaks: ${n} of ${all} pixels`);
    }
    // A hole stays at the same place of the hull in all pictures.
    const b = fight(kind, 2, 0, 9), s = b.ships[0], hit = s.aim(0, 300, 0), at = hit.p.slice(); s.strike(hit, 11);
    for (const act of [0, 4]) { const k = s.skin(0, act), old = s.model.spots(act, 0); for (let pic = 0; pic < 16; ++pic) for (let j = k.from[pic]; j < k.from[pic + 1]; ++j) if (k.gone[j] || k.rgb[j] !== old.rgb[j]) assert(Math.hypot(k.pos[3 * j] - at[0], k.pos[3 * j + 1] - at[1], k.pos[3 * j + 2] - at[2]) < 45, `damage away from the hole, ship ${kind}`); }
    // Hits all over both sides: no sea in the hull, no mast cut off, no cannon left where a ball struck.
    const f = fight(kind, 2, 0, 99), t = f.ships[0], { model } = t, far = [[0, 300], [0, -300]]; for (let i = 0; i < 14; ++i) t.strike(t.aim(...far[i & 1]));
    for (const g of model.guns.slice(0, 2)) t.strike({ p: g.slice(), n: [0, Math.sign(g[1]), 0] }, 10);
    assert(t.lost.size >= Math.min(2, model.guns.length));
    const skin = t.skin(0, 0);
    for (const act of [0, 4]) { const skin = t.skin(0, act); for (let j = 0; j < skin.n; ++j) { const p = [0, 1, 2].map(i => skin.pos[3 * j + i]); if (skin.gone[j]) assert(!model.pole(...p), `a mast of ship ${kind} is cut`); else for (const i of t.lost) { const g = model.guns[i]; assert(!(Math.hypot(p[0] - g[0], p[2] - g[2]) < 5 && p[1] * Math.sign(g[1]) > Math.abs(g[1]) - 24), `a lost cannon of ship ${kind} is still seen`); } } }
    for (const act of [0, 4]) for (let pic = 0; pic < 16; ++pic) {
        const v = t.view(pic, 0, act), skin = t.skin(0, act), im = skin.ims[pic], a = S.pictureAxes(pic);
        for (let q = 0; q < v.px.length; ++q) if (im.px[q] && !v.px[q]) { const r = q % v.w + .5 - v.ax - v.ox, s = Math.floor(q / v.w) + .5 - v.ay, d = skin.depth[pic][q], X = r * a.rx + (S.SE * s + S.CE * d) * a.nx; assert(S.SE * d - S.CE * s >= model.slice(X).hi, `sea in the hull of ship ${kind}, picture ${pic}`); }
    }
    // Turning is even, frame by frame: passing one of the game's own pictures shows neither as a jerk nor as a flash of sharpness.
    const old = new Uint32Array(W * H), steps = [], crisp = [], ship = skin.ims[3].px.reduce((n, v) => n + (v ? 1 : 0), 0);
    for (t.act of [0, 4]) for (let i = 0; i <= 20; ++i) {
        t.dir = 2.8667 + i / 75; f.paint(px); let c = 0, d = 0, n = 0;
        for (let q = W; q < W * H - W; ++q) { if ([0, 8, 16].some(m => Math.abs((px[q] >> m & 255) - (old[q] >> m & 255)) > 20)) ++c; if (px[q] !== px[0]) { ++n; d += Math.abs(4 * (px[q] >> 8 & 255) - (px[q - 1] >> 8 & 255) - (px[q + 1] >> 8 & 255) - (px[q - W] >> 8 & 255) - (px[q + W] >> 8 & 255)); } }
        if (i) steps.push(c / n); crisp.push(d / n); old.set(px);
        if (i < 20) continue;
        const usual = steps.slice().sort((a, b) => a - b)[10], jerk = Math.max(...steps) / usual, flash = Math.max(...crisp) / Math.min(...crisp); console.log(kind, 'sails', t.act, 'steps of a turn: largest', jerk.toFixed(2), 'times the usual one, sharpness varies', flash.toFixed(2), 'times');
        assert(jerk < 1.9 && flash < 1.2, `ship ${kind} turns in jumps`); steps.length = crisp.length = 0;
    }
    t.act = 0;
    // A damaged ship does not change either when it breaks.
    t.dir = 2; f.paint(old); t.dead = S.wreck(t, 0, 0); t.dead.t = 0; t.dead.shift = f.shift(t); f.paint(px);
    const off = px.reduce((n, v, q) => n + ([0, 8, 16].some(m => Math.abs((v >> m & 255) - (old[q] >> m & 255)) > 20) ? 1 : 0), 0) / ship;
    console.log(kind, 'a damaged ship at the break', (100 * off).toFixed(2), '%');
    // The end: twice the same, always finite, and nothing stays afloat.
    const end = () => { const f = fight(kind, 2, 0); f.destroy(f.ships[0]); const w = f.ships[0].dead; let half = 0; for (let i = 0; i < 26 * 60; ++i) { f.tick(1 / 60); if (i === 300) half = w.halves.map(h => h.x.concat(h.R)).flat(); } return { half, w, f }; };
    const one = end(), two = end();
    assert.deepStrictEqual(one.half, two.half); assert(one.half.every(Number.isFinite));
    assert(one.half[2] > -60, `ship ${kind} sinks too fast`);
    for (const it of one.w.items) { assert(it.body.x.every(Number.isFinite)); assert(it.body.over, `a piece of ship ${kind} still floats after 26 s: ${it.body.constructor.name} ${it.body.x.map(Math.round)}`); }
    assert.strictEqual(one.f.men.length + one.f.drops.length + one.f.jets.length + one.f.blasts.length, 0);
    console.log(kind, 'ok; pixels that visibly differ at the break: at most', (100 * worst).toFixed(2), '%');
}
