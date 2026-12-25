// Renders the showcase films: node tools/ragdoll_showcase/film.js [film or scene ...]
// Needs ffmpeg and the files of pack_art.py and the landscape pictures in cache/ragdoll_showcase; writes ragdoll.mp4 (the
// ragdolls) and blood.mp4 (the blood and gore option) there.
// The films show original game art: they stay in the git-ignored cache folder, never commit or publish them.
'use strict';
const fs = require('fs'), path = require('path'), { spawn, execFileSync } = require('child_process');
const K = require('./ragdoll.js'), S = require('./stage.js');
const CACHE = path.join(__dirname, '..', '..', 'cache', 'ragdoll_showcase'), W = 960, H = 540, FPS = 60, DT = 1000 / FPS;
const INK = 0xff0e1114;

const bin = fs.readFileSync(path.join(CACHE, 'art.bin'));
const art = new K.Art(bin.buffer.slice(bin.byteOffset, bin.byteOffset + bin.length));
const land = name => {
    const b = execFileSync('ffmpeg', ['-v', 'error', '-i', path.join(CACHE, `ground_${name}.jpg`), '-f', 'rawvideo', '-pix_fmt', 'rgba', '-'], { maxBuffer: 1 << 26 });
    return { w: 1600, h: 1000, px: new Uint32Array(b.buffer.slice(b.byteOffset, b.byteOffset + b.length)) };
};
const ground = [0, 1, 2, 3].map(rot => ({ get(group) { return this[group] || (this[group] = land(`r${rot}_z${group}`)); } })).map(g => new Proxy(g, { get: (o, k) => o.get(k) }));

/** One window of the picture: a world seen by its own camera. `speed(ms since the blow landed)` = playing speed, `k` = enlarged so many times. */
class Window {
    constructor(world, view, on, x = 0, y = 0, w = W, h = H, speed = () => 1, { blood = false, k = 1, on: place = ground } = {}) {
        Object.assign(this, { world, view, on, x, y, w, h, speed, blood, k, stage: new S.Stage(art, place), px: new Uint32Array(w / k * h / k) });
    }
    lands() { const m = this.world.men.find(m => m.dead); return m ? m.dead.lands : Infinity; }
    paint(out) {
        const slow = this.speed(this.world.now - this.lands()), { k } = this, w = this.w / k;
        this.stage.paint(this.px, w, this.h / k, this.world, this.view, this.on, slow < 1 ? 1 : 4, this.blood);
        for (let r = 0; r < this.h; ++r) {
            const row = this.px.subarray(Math.floor(r / k) * w, Math.floor(r / k) * w + w), to = (this.y + r) * W + this.x;
            if (k === 1) out.set(row, to); else for (let c = 0; c < this.w; ++c) out[to + c] = row[Math.floor(c / k)];
        }
        this.world.step(DT * slow);
    }
}
const bar = (out, x, y, w, h, c = INK) => { for (let r = y; r < y + h; ++r) out.fill(c, r * W + x, r * W + x + w); };
/** Draws a game picture `k` times as large with its anchor at x, y. */
function stamp(out, im, x, y, k, alpha = 1) {
    for (let r = 0; r < im.h * k; ++r) for (let c = 0; c < im.w * k; ++c) {
        const v = im.px[Math.floor(r / k) * im.w + Math.floor(c / k)], X = Math.round(x - im.ax * k + c), Y = Math.round(y - im.ay * k + r);
        if (!v || X < 0 || Y < 0 || X >= W || Y >= H) continue;
        const q = Y * W + X, o = out[q], a = alpha, m = s => Math.round((o >> s & 255) * (1 - a) + (v >> s & 255) * a);
        out[q] = (0xff000000 | m(16) << 16 | m(8) << 8 | m(0)) >>> 0;
    }
}
function line(out, x0, y0, x1, y1, c, thick) {
    const n = Math.ceil(Math.hypot(x1 - x0, y1 - y0)) || 1;
    for (let i = 0; i <= n; ++i) { const x = Math.round(x0 + (x1 - x0) * i / n), y = Math.round(y0 + (y1 - y0) * i / n); for (let a = 0; a < thick; ++a) for (let b = 0; b < thick; ++b) if (x + b >= 0 && x + b < W && y + a >= 0 && y + a < H) out[(y + a) * W + x + b] = c; }
}
const rgb = (r, g, b) => (0xff000000 | b << 16 | g << 8 | r) >>> 0;
const PARTS = [rgb(232, 86, 72), rgb(94, 176, 96), rgb(64, 140, 120), rgb(240, 206, 92), rgb(214, 128, 206), rgb(250, 226, 150), rgb(238, 176, 232), rgb(236, 142, 60), rgb(78, 132, 226), rgb(248, 190, 130), rgb(142, 186, 246), rgb(240, 240, 240)];
const P = K.P, BONES = [[P.head, P.neck], [P.neck, P.shL], [P.neck, P.shR], [P.shL, P.elL], [P.elL, P.haL], [P.shR, P.elR], [P.elR, P.haR], [P.shL, P.hipL], [P.shR, P.hipR], [P.hipL, P.hipR], [P.hipL, P.knL], [P.knL, P.ftL], [P.hipR, P.knR], [P.knR, P.ftR], [P.wA, P.wB]];

// ---------------------------------------------------------------- the scenes: {seconds, frame(out, t), text: [[from, to, x, y, size, words]]}

const TOP = 26, LOW = 480;
const slowAfter = (a, b, s) => ms => ms > a && ms < b ? s : 1;
const GORY = { blood: true }, WITHOUT_WITH = [['Ragdoll', true, false], ['Ragdoll with blood and gore', true, true]];

const scenes = {
    title() {
        const w = new Window(S.volley(art, 10, [700, 704, 701, 703, 702, 709, 708, 713, 700, 704, 703], 4), { rot: 0, group: 0, x: .4, y: -.4 }, true, 0, 0, W, H, slowAfter(-30, 1100, .28));
        return { seconds: 7.6, frame: out => w.paint(out), text: [[.2, 3.1, 'c', 60, 34, "Ragdoll deaths for OPEN1503"], [.2, 3.1, 'c', 122, 15, "A showcase made from the game's own pictures. The game itself has not been changed."]] };
    },
    melee: () => compare(704, 700, 'fights', 'Killed in melee: thrown just a little', 4.4, 5, .25),
    ranged: () => compare(709, 704, 'walks', 'Killed by an arrow, bolt or bullet: a little harder', 4.6, 3, -1.6),
    cannon: () => compare(710, 703, 'stands', 'Killed by a cannon: hardest of all', 5, 2, -1.3),
    three() {
        const rows = [[704, 'Melee'], [709, 'Ranged'], [710, 'Cannon']], h = 180, text = [[0, 9, 'c', TOP, 17, 'The same soldier, the same moment, three kinds of hit (slow motion)']];
        const wins = rows.map(([by], i) => {
            const make = () => S.duel(art, by, 700, 'stands', 10, 10, 11), probe = make();
            while (!probe.men[1].dead) probe.step(DT);
            const world = make(), lead = probe.men[1].dead.lands;
            while (world.now < lead - 350) world.step(DT);          // all three blows land together
            return new Window(world, { rot: 0, group: 0, x: -2, y: .6 }, true, 0, i * h, W, h, slowAfter(-60, 1e9, .25));
        });
        rows.forEach(([, name], i) => text.push([0, 9, 24, i * h + h - 42, 16, name]));
        return { seconds: 8, text, frame: out => { wins.forEach(w => w.paint(out)); bar(out, 0, h - 1, W, 2); bar(out, 0, 2 * h - 1, W, 2); } };
    },
    how() {
        const kind = 703, act = S.ATTACK, i = 6, ref = 1, body = K.carve(art, kind, act, i, 0, ref, S.COLOURS[0]), parts = { ...body, rgb: Uint32Array.from(body.part, p => PARTS[p]) };
        const fall = K.Ragdoll.aim(body.rig, 0, 0, ref * 2, 'ranged', [-1, 1], 8), X = W / 2, Y = 430, Z = 4;
        const pose = a => { const c = Math.cos(a), s = Math.sin(a), m = new Float64Array(144); for (let b = 0; b < 12; ++b) m.set([-c, -s, 0, s, -c, 0, 0, 0, 1, 0, 0, 0], 12 * b); return { m, joints: body.rig.J.map(j => [-c * j[0] - s * j[1], s * j[0] - c * j[1], j[2]]) }; };
        const bones = (out, joints, at) => {
            const p = joints.map(j => { const x = (j[0] - at[0]) * Math.SQRT1_2, y = (j[1] - at[1]) * Math.SQRT1_2; return [X + (y - x) * Z, Y + ((x + y) / 2 - (j[2] - at[2]) * K.UP) * Z]; });
            for (const [a, b] of BONES) if (p[a] && p[b]) line(out, ...p[a], ...p[b], 0xff101010, 5);
            for (const q of p) line(out, q[0] - 2, q[1] - 2, q[0] + 2, q[1] - 2, 0xffffffff, 6);
        };
        return {
            seconds: 17,
            text: [[0, 4, 'c', LOW, 17, 'The game holds 8 pictures of every pose, one from each side.'], [4.2, 8, 'c', LOW, 17, 'Together they give a solid body, coloured with the original pixels.'],
                [8.2, 12, 'c', LOW, 17, 'The body gets joints: head, torso, arms, legs and weapon.'], [12.2, 17, 'c', LOW, 17, "On death, physics takes over. The first picture is the game's own, pixel for pixel."]],
            frame(out, t) {
                out.fill(0xff182028);
                const turn = ref + Math.max(0, t - 3.4) * 1.0, near = Math.round(turn) & 7, still = t > 12;
                for (let k = 0; k < 8; ++k) {                   // the 8 pictures; the one the body is passing lights up
                    const seen = Math.min(1, Math.max(0, (t - .2 - k * .16) / .2)), hot = t > 3.4 && (still ? k === ref : k === near);
                    if (hot) bar(out, 60 + k * 105, 24, 105, 118, 0xff2b5a80);
                    if (seen) stamp(out, art.frame(kind, act, 0, k, i, S.COLOURS[0]), 112 + k * 105, 128, 1.75, seen);
                }
                if (t < 3.4) return;
                if (!still) {
                    const p = pose(turn * Math.PI / 4), look = t > 8.2;
                    stamp(out, K.draw(look ? parts : body, p, [0, 0, 0], 0).body, X, Y, Z, Math.min(1, (t - 3.4) / .5));
                    if (look) bones(out, p.joints, [0, 0, 0]);
                    return;
                }
                const ms = Math.max(0, t - 12.9) * 1000 * .35, at = fall.shown(ms, 1), pic = K.photo(body, fall, at.index, 0, art.frame(kind, act, 0, ref, i, 0, true)), [x, y] = fall.place(at.pose);
                const gx = (x + at.slide[0]) * Math.SQRT1_2, gy = (y + at.slide[1]) * Math.SQRT1_2, sx = X - 90 + (gy - gx) * Z, sy = Y + (gx + gy) / 2 * Z;
                const dark = { ...pic.shadow, px: pic.shadow.px.map(v => v && 0xff101418) };
                stamp(out, dark, sx, sy, Z); stamp(out, pic.body, sx, sy - at.slide[2] * K.UP * Z, Z);
            },
        };
    },
    battle() {
        const w = new Window(S.battle(art, 1, 9), { rot: 0, group: 0 }, true);
        return { seconds: 12.5, frame: out => w.paint(out), text: [[.2, 4, 'c', LOW, 17, 'A small battle at normal speed']] };
    },
    views() {
        const kinds = [700, 704, 701, 703, 702, 709, 708], h = H / 2, w = W / 2;
        const wins = [0, 1, 2, 3].map(rot => new Window(S.volley(art, 9, kinds, 6), { rot, group: 1 }, true, (rot & 1) * w, (rot >> 1) * h, w, h, slowAfter(-30, 1200, .4)));
        return { seconds: 6, text: [[0, 6, 'c', LOW, 17, 'The same shot in all four view directions']], frame: out => { wins.forEach(q => q.paint(out)); bar(out, w - 1, 0, 2, H); bar(out, 0, h - 1, W, 2); } };
    },
    zooms() {
        const at = [0, 480, 760, W], wins = [0, 1, 2].map(group => new Window(S.volley(art, 9, [700, 704, 701, 703, 702, 709, 708], 6), { rot: 0, group }, true, at[group], 0, at[group + 1] - at[group], H, slowAfter(-30, 1200, .4)));
        return { seconds: 6, text: [[0, 6, 'c', LOW, 17, 'The same shot at all three zoom steps']], frame: out => { wins.forEach(q => q.paint(out)); bar(out, at[1] - 1, 0, 2, H); bar(out, at[2] - 1, 0, 2, H); } };
    },
    option() {
        const make = on => new Window(S.duel(art, 710, 704, 'fights', 10, 10, 2), { rot: 0, group: 0, x: -.9, y: .9 }, on), wins = [make(true), make(false)];
        const open = 2.4, half = open + 3.6, words = [['The switch sits in the options menu', 'Switched on: ragdolls'], ['Switched off', "Switched off: today's animations, unchanged"]];
        return {
            seconds: 2 * half, menu: [[0, open, 'on'], [half, half + open, 'off']],
            frame(out, t) { const w = wins[t < half ? 0 : 1]; w.speed = () => t % half < open ? 0 : 1; w.paint(out); },         // the fight waits for the menu
            text: words.flatMap(([a, b], i) => [[i * half, i * half + open, 'c', LOW, 17, a], [i * half + open, (i + 1) * half, 'c', LOW, 17, b]]),
        };
    },

    blood_title() {
        const w = new Window(S.volley(art, 10, [700, 704, 701, 703, 702, 709, 708, 713, 700, 704, 703], 4), { rot: 0, group: 0, x: .4, y: -.4 }, true, 0, 0, W, H, slowAfter(-30, 1100, .28), GORY);
        return { seconds: 8.4, frame: out => w.paint(out), text: [[.2, 3.1, 'c', 60, 34, 'Blood and gore for the ragdolls'], [.2, 3.1, 'c', 122, 15, 'An option of its own: ragdolls work with it and without it. The game itself has not been changed.']] };
    },
    blood_melee: () => compare(704, 700, 'fights', 'Killed in melee: the blow cuts off a limb', 5, 10, .25, WITHOUT_WITH),
    blood_melee_close: () => close(704, 703, 'stands', 'Melee, close up and in slow motion', 7, 2, .3, 3, 1100),
    blood_ranged: () => compare(709, 704, 'walks', 'Killed by an arrow, bolt or bullet: wounds, but no limbs lost', 5, 3, -1.6, WITHOUT_WITH),
    blood_ranged_close: () => close(709, 700, 'stands', 'Ranged, close up and in slow motion', 6.5, 6, .3, 3, 900),
    blood_cannon: () => compare(710, 703, 'stands', 'Killed by a cannon: one to three limbs are torn off', 5.6, 2, -1.3, WITHOUT_WITH),
    blood_cannon_close: () => close(710, 704, 'fights', 'Cannon, close up and in slow motion', 8.5, 1, 1.05, 2, 1400),
    blood_kinds() {
        const w = W / 4, h = H / 2, kinds = [700, 702, 703, 704, 701, 708, 709, 713];
        const wins = kinds.map((kind, i) => new Window(S.duel(art, i < 4 ? 704 : 700, kind, i & 1 ? 'fights' : 'stands', 10, 10, 20 + i), { rot: 0, group: 0, x: -.15, y: -.45 }, true, (i & 3) * w, (i >> 2) * h, w, h, slowAfter(-60, 1500, .5), GORY));
        return { seconds: 6, frame: out => { wins.forEach(q => q.paint(out)); for (const i of [1, 2, 3]) bar(out, i * w - 1, 0, 2, H); bar(out, 0, h - 1, W, 2); },
            text: [[0, 6, 'c', TOP, 17, 'All eight kinds of soldiers, every fall different'], ...kinds.map((kind, i) => [0, 6, (i & 3) * w + 14, (i >> 2) * h + h - 40, 13, S.UNITS[kind].name])] };
    },
    blood_ground() {
        const h = H / 3, rows = [['Grass', [[land('grass')]], 704, 2], ['Sand', ground, 700, 7], ['Snow', [[land('snow')]], 703, 10]];
        const wins = rows.map(([, on, victim, seed], i) => new Window(S.duel(art, 710, victim, 'stands', 10, 10, seed), { rot: 0, group: 0, x: -2, y: .6 }, true, 0, i * h, W, h, slowAfter(-60, 1300, .4), { blood: true, on }));
        return { seconds: 7, frame: out => { wins.forEach(q => q.paint(out)); bar(out, 0, h - 1, W, 2); bar(out, 0, 2 * h - 1, W, 2); }, text: rows.map(([name], i) => [0, 7, 24, i * h + h - 42, 16, name]) };
    },
    blood_battle() {
        const w = new Window(S.battle(art, 1, 9), { rot: 0, group: 0 }, true, 0, 0, W, H, () => 1, GORY);
        return { seconds: 14, frame: out => w.paint(out), text: [[.2, 4, 'c', LOW, 17, 'A small battle at normal speed'], [8, 13, 'c', LOW, 17, 'Bodies vanish after 5 seconds, as today; the blood soaks away after 20']] };
    },
    blood_views() {
        const kinds = [700, 704, 701, 703, 702, 709, 708], h = H / 2, w = W / 2;
        const wins = [0, 1, 2, 3].map(rot => new Window(S.volley(art, 9, kinds, 6), { rot, group: 1 }, true, (rot & 1) * w, (rot >> 1) * h, w, h, slowAfter(-30, 1200, .4), GORY));
        return { seconds: 6, text: [[0, 6, 'c', LOW, 17, 'The same shot in all four view directions']], frame: out => { wins.forEach(q => q.paint(out)); bar(out, w - 1, 0, 2, H); bar(out, 0, h - 1, W, 2); } };
    },
    blood_zooms() {
        const at = [0, 480, 760, W], wins = [0, 1, 2].map(group => new Window(S.volley(art, 9, [700, 704, 701, 703, 702, 709, 708], 6), { rot: 0, group }, true, at[group], 0, at[group + 1] - at[group], H, slowAfter(-30, 1200, .4), GORY));
        return { seconds: 6, text: [[0, 6, 'c', LOW, 17, 'The same shot at all three zoom steps']], frame: out => { wins.forEach(q => q.paint(out)); bar(out, at[1] - 1, 0, 2, H); bar(out, at[2] - 1, 0, 2, H); } };
    },
    blood_option() {
        const make = (on, blood) => new Window(S.duel(art, 710, 704, 'fights', 10, 10, 2), { rot: 0, group: 0, x: -.9, y: .9 }, on, 0, 0, W, H, () => 1, { blood }), wins = [make(true, true), make(true, false), make(false, false)];
        const open = 2.4, part = open + 3.6, words = [['A second switch below the first', 'Both on: ragdolls with blood and gore'], ['Blood and gore off', 'Ragdolls without blood, exactly as you saw them before'], ['Ragdolls off: the second switch disappears', "Today's animations, unchanged"]];
        return {
            seconds: 3 * part, menu: [['blood', 72], ['noblood', 72], ['off', 34]].map(([name, high], i) => [i * part, i * part + open, name, high]),
            frame(out, t) { const w = wins[Math.min(2, Math.floor(t / part))]; w.speed = () => t % part < open ? 0 : 1; w.paint(out); },
            text: words.flatMap(([a, b], i) => [[i * part, i * part + open, 'c', LOW, 17, a], [i * part + open, (i + 1) * part, 'c', LOW, 17, b]]),
        };
    },
};
const films = { ragdoll: Object.keys(scenes).filter(n => !n.startsWith('blood_')), blood: Object.keys(scenes).filter(n => n.startsWith('blood_')) };

/** The same blow twice: above as the game plays it today, below with the ragdoll; or what `rows` says: [name, ragdoll, blood]. */
function compare(by, victim, pose, title, seconds, seed, x, rows = [['Today', false], ['Ragdoll', true]]) {
    const h = H / 2, wins = rows.map(([, on, blood], i) => new Window(S.duel(art, by, victim, pose, 10, 10, seed), { rot: 0, group: 0, x: -x, y: x }, on, 0, i * h, W, h, undefined, { blood }));
    return { seconds, frame: out => { wins.forEach(w => w.paint(out)); bar(out, 0, h - 1, W, 2); }, text: [[0, seconds, 'c', TOP, 17, title], ...rows.map(([name], i) => [0, seconds, 24, (i + 1) * h - 44, 17, name])] };
}
/** One kill, `k` times as large and slowed down for the first `ms`. */
function close(by, victim, pose, title, seconds, seed, x, k, ms) {
    const world = S.duel(art, by, victim, pose, 10, 10, seed), w = new Window(world, { rot: 0, group: 0, x: -x, y: x }, true, 0, 0, W, H, slowAfter(-60, ms, .25), { blood: true, k });
    while (world.now < 600) world.step(S.STEP);
    return { seconds, frame: out => w.paint(out), text: [[0, seconds, 'c', LOW, 17, title]] };
}

// ---------------------------------------------------------------- film

const file = name => path.join(CACHE, `part_${name}.mp4`);
const ffmpeg = args => spawn('ffmpeg', ['-v', 'error', '-y', ...args], { cwd: 'C:/Windows/Fonts', stdio: ['pipe', 'inherit', 'inherit'] });      // cwd: font names need no path

async function render(name) {
    const { seconds, frame, text, menu = [] } = scenes[name](), out = new Uint32Array(W * H), bytes = Buffer.from(out.buffer);
    const draw = text.map(([from, to, x, y, size, words]) => {
        const t = words.replace(/\\/g, '').replace(/[:,%]/g, '\\$&').replace(/'/g, '’');
        return `drawtext=fontfile=georgia.ttf:text='${t}':fontsize=${size * 2}:fontcolor=0xf0e6d2:box=1:boxcolor=0x1d1813@0.82:boxborderw=${Math.round(size * .9)}:x=${x === 'c' ? '(w-text_w)/2' : x * 2}:y=${y * 2}:enable='between(t,${from},${to})'`;
    });
    // The game's own settings tab, drawn by its UI code with the planned switches added; the box marks them.
    const over = menu.map(([from, to, , high = 34], i) => `[v${i}];[v${i}][${i + 1}]overlay=540:260:enable='between(t,${from},${to - .02})',drawbox=570:470:500:${high}:0xd98a2b:3:enable='between(t,${from},${to - .02})'`);
    // Players guess the colours of a film that does not name them, and get the reds wrong.
    const base = '[0]scale=1920:1080:flags=neighbor:out_color_matrix=bt709:out_range=tv,format=yuv420p,setparams=range=tv:colorspace=bt709:color_primaries=bt709:color_trc=bt709';
    const enc = ffmpeg(['-f', 'rawvideo', '-pix_fmt', 'rgba', '-s', `${W}x${H}`, '-r', String(FPS), '-i', '-', ...menu.flatMap(m => ['-i', path.join(CACHE, `menu_${m[2]}.png`)]),
        '-filter_complex', [base + over.join(''), ...draw].join(','), '-c:v', 'libx264', '-preset', 'medium', '-crf', '22', '-g', '600', '-pix_fmt', 'yuv420p', '-threads', '3', file(name)]);
    const end = new Promise((ok, no) => enc.on('close', c => c ? no(new Error(`ffmpeg: ${name}`)) : ok()));
    for (let i = 0; i < Math.round(seconds * FPS); ++i) {
        frame(out, i / FPS);
        if (!enc.stdin.write(Buffer.from(bytes))) await new Promise(ok => enc.stdin.once('drain', ok));
    }
    enc.stdin.end();
    await end;
}

async function main() {
    if (process.argv[2] === '--part') return render(process.argv[3]);
    const want = process.argv.slice(2), now = Object.entries(films).filter(([film, names]) => !want.length || want.includes(film) || names.some(n => want.includes(n)));
    const parts = now.flatMap(([film, names]) => names.filter(n => !want.length || want.includes(film) || want.includes(n)));
    await Promise.all(parts.map(n => new Promise((ok, no) => spawn(process.execPath, [__filename, '--part', n], { stdio: 'inherit' }).on('close', c => c ? no(new Error(n)) : ok()))));
    for (const [film, names] of now) {
        const out = path.join(CACHE, `${film}.mp4`), list = path.join(CACHE, `${film}.txt`);
        fs.writeFileSync(list, names.map(n => `file '${path.basename(file(n))}'`).join('\n'));
        const join = ffmpeg(['-f', 'concat', '-i', list, '-c', 'copy', '-movflags', '+faststart', out]);
        await new Promise((ok, no) => join.on('close', c => c ? no(new Error('join')) : ok()));
        console.log(out, (fs.statSync(out).size / 1e6).toFixed(1), 'MB');
    }
}
module.exports = { scenes, W, H, FPS };
if (require.main === module) main().catch(e => { console.error(e); process.exit(1); });
