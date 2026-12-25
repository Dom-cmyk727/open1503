// Renders the ship combat showcase: node tools/ship_showcase/film.js [scene ...]
// Needs ffmpeg and the files of pack_art.py and sea.sh in cache/ship_showcase; writes ship_combat.mp4 there.
// The film shows original game art: it stays in the git-ignored cache folder, never commit or publish it.
'use strict';
const fs = require('fs'), path = require('path'), { spawn, execFileSync } = require('child_process');
const K = require('../ragdoll_showcase/ragdoll.js'), { Battle, Today } = require('./stage.js');
const CACHE = path.join(__dirname, '..', '..', 'cache', 'ship_showcase'), W = 960, H = 540, FPS = 60, SEA_FPS = 15;

const load = file => { const b = fs.readFileSync(file); return new K.Art(b.buffer.slice(b.byteOffset, b.byteOffset + b.length)); };
const art = load(path.join(CACHE, 'art.bin')); art.crew = load(path.join(CACHE, '..', 'ragdoll_showcase', 'art.bin'));
const SIZE = W * H * 3, N = 30, pieces = new Map();
/** Sea pictures `part` .. `part` + 30 of a zoom step; the last few pieces are kept, all windows share them. */
function piece(group, part) {
    const key = `${group},${part}`;
    if (!pieces.has(key)) {
        if (pieces.size > 3) pieces.delete(pieces.keys().next().value);
        pieces.set(key, execFileSync('ffmpeg', ['-v', 'error', '-ss', String(Math.max(0, part - .01) / SEA_FPS), '-i', path.join(CACHE, `sea_${group}.mkv`), '-frames:v', String(N + 1), '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-'], { maxBuffer: (N + 1) * SIZE + 1024 }));
    }
    return pieces.get(key);
}
/** The water at t seconds as floats, `w` x `h` around the middle. */
const water = (group, w, h) => (t, out) => {
    const f = t * SEA_FPS, i = Math.floor(f), u = f - i, part = Math.floor(i / N) * N, b = piece(group, part), x0 = (W - w) >> 1, y0 = (H - h) >> 1;
    if (b.length < (i - part + 2) * SIZE) throw new Error(`the sea of zoom step ${group} ends before ${t} s`);
    for (let y = 0, o = 0; y < h; ++y) for (let p = (i - part) * SIZE + 3 * ((y + y0) * W + x0), e = p + 3 * w; p < e; ++p) out[o++] = b[p] + (b[p + SIZE] - b[p]) * u;
};

/** One window of the picture: a fight seen by its own camera. `plan`: [seconds, attacker, victim, shots]; `speed(seconds)` = playing speed; `k` = enlarged so many times. */
class Window {
    constructor(Kind, ships, view, plan, [x, y, w, h], { speed = () => 1, k = 1, seed = 3, start = 0 } = {}) {
        const v = { W: w / k, H: h / k, group: 0, ...view };
        Object.assign(this, { x, y, w, h, k, speed, plan: plan.slice().sort((a, b) => a[0] - b[0]), dt: 1 / FPS, px: new Uint32Array(v.W * v.H), fight: new Kind(art, ships, v, water(v.group, v.W, v.H), seed) });
        while (this.fight.now < start) this.go(1 / FPS);
    }
    go(dt) { const { fight, plan } = this; while (plan.length && fight.now >= plan[0][0]) { const [, a, b, n = 4] = plan.shift(), from = fight.ships[a], at = fight.ships[b]; if (!from.dead && !at.dead) fight.fire(from, at, n); } fight.step(this.dt = dt); }
    paint(out) {
        const { k, w, h } = this, W1 = w / k; this.fight.paint(this.px, this.dt);
        for (let r = 0; r < h; ++r) { const row = this.px.subarray(Math.floor(r / k) * W1, Math.floor(r / k) * W1 + W1), to = (this.y + r) * W + this.x; if (k === 1) out.set(row, to); else for (let c = 0; c < w; ++c) out[to + c] = row[Math.floor(c / k)]; }
        this.go(this.speed(this.fight.now) / FPS);
    }
}
const bar = (out, x, y, w, h) => { for (let r = y; r < y + h; ++r) out.fill(0xff0e1114, r * W + x, r * W + x + w); };

// ---------------------------------------------------------------- the scenes: {seconds, frame(out, t), text: [[from, to, x, y, size, words]]}

const TOP = 22, LOW = 484, FULL = [0, 0, W, H], LEFT = [0, 0, W / 2, H], RIGHT = [W / 2, 0, W / 2, H];
/** The hit ship in the middle, its broadside to the viewer; the attacker lies at the lower left. */
const duel = (kind, by, hp, seed = 5) => [{ kind, side: 1, x: 0, y: 0, dir: 2, hp, seed }, { kind: by, side: 0, x: 7.4, y: -.5, dir: 2, seed: seed + 1 }];
const single = f => wins => ({ frame: out => wins.forEach(w => w.paint(out)), ...f });
const versus = (seconds, title, ships, view, plan, speed) => {
    const wins = [[Today, LEFT], [Battle, RIGHT]].map(([Kind, at]) => new Window(Kind, ships(), view, plan, at, { speed }));
    return { seconds, frame: out => { wins.forEach(w => w.paint(out)); bar(out, W / 2 - 1, 0, 2, H); }, text: [[0, seconds, 'c', TOP, 17, title], [0, seconds, 24, LOW, 17, 'Today'], [0, seconds, W / 2 + 24, LOW, 17, 'New']] };
};

const scenes = {
    title: () => single({ seconds: 9, text: [[.3, 3.4, 'c', 60, 34, 'Ship combat for OPEN1503'], [.3, 3.4, 'c', 122, 15, "A showcase made from the game's own pictures. The game itself has not been changed."]] })([
        new Window(Battle, duel(1501, 1507, 30), { x: 1.75, y: -1.55 }, [[.4, 1, 0], [2.5, 1, 0], [4.4, 1, 0]], FULL, { speed: t => t > 4.95 ? .3 : 1 })]),
    hits: () => versus(8, 'The same broadsides', () => duel(1501, 1507, 30), { x: -.9, y: -.9 }, [[.3, 1, 0], [2.5, 1, 0], [4.7, 1, 0]]),
    close: () => single({ seconds: 8, text: [[0, 8, 'c', LOW, 17, 'Every ball smashes a hole; a cannon that is hit is torn out (slow motion)']] })([
        new Window(Battle, duel(1501, 1507, 30, 9), { x: -.15, y: -.15 }, [[.1, 1, 0], [1.05, 1, 0]], FULL, { speed: () => .25, k: 3, start: .5 })]),
    sinking: () => versus(22, 'The last hit', () => duel(1501, 1507, 6), { x: -1, y: -1 }, [[.3, 1, 0], [1.9, 1, 0]]),
    slow: () => single({ seconds: 12, text: [[0, 12, 'c', LOW, 17, 'It blows up and breaks in half (slow motion)']] })([
        new Window(Battle, duel(1507, 1501, 3, 8), { x: -.4, y: -2 }, [[.1, 1, 0]], FULL, { speed: () => .25, start: .45 })]),
    turn: () => {                               // it sails a curve and is hit on both sides
        const w = new Window(Battle, [{ kind: 1506, side: 2, x: .24, y: -1.19, dir: 15.5, hp: 99, seed: 4, act: 4, sails: .38 }, { kind: 1507, side: 0, x: 13, y: -2, dir: 2, seed: 6 }], { x: -1.7, y: -1.7 }, [.1, 1, 1.9, 9.2, 10.2, 11.2].map(t => [t, 1, 0]), FULL, { k: 2 });
        w.fight.ships[0].turning = .8; return single({ seconds: 16, text: [[0, 16, 'c', TOP, 17, 'A damaged ship turns: cannons that were hit are gone']] })([w]);
    },
    kinds: () => {
        const kinds = [1501, 1506, 1504, 1507, 1508, 1503, 1505, 1502], names = ['Large warship', 'Medium warship', 'Small warship', 'Large pirate ship', 'Small pirate ship', 'Large trading ship', 'Medium trading ship', 'Small trading ship'], w = W / 4, h = H / 2;
        const wins = kinds.map((kind, i) => new Window(Battle, duel(kind, 1501, 3, 20 + i), { group: 1, x: -1, y: -1 }, [[.1 + .12 * i, 1, 0]], [i % 4 * w, (i >> 2) * h, w, h], { seed: 30 + i }));
        return { seconds: 13, frame: out => { wins.forEach(q => q.paint(out)); for (const x of [1, 2, 3]) bar(out, x * w - 1, 0, 2, H); bar(out, 0, h - 1, W, 2); }, text: names.map((n, i) => [0, 13, i % 4 * w + 10, (i >> 2) * h + h - 32, 12, n]) };
    },
    zooms: () => {
        const w = W / 3, wins = [0, 1, 2].map(g => new Window(Battle, duel(1501, 1507, 3, 5), { group: g, x: -.8, y: -.8 }, [[.2, 1, 0]], [g * w, 0, w, H]));
        return { seconds: 8, frame: out => { wins.forEach(q => q.paint(out)); bar(out, w - 1, 0, 2, H); bar(out, 2 * w - 1, 0, 2, H); }, text: [[0, 8, 'c', TOP, 17, 'The three zoom steps']] };
    },
    battle: () => {
        const line = (side, x, y, dir, kinds) => kinds.map(([kind, hp], i) => ({ kind, side, x: x + i * 5.4, y: y + i * 5.4 * -1, dir, hp, act: 4, sails: .28, seed: 50 + side * 10 + i }));
        const ships = [...line(0, -5.6, -.6, 2, [[1506, 14], [1501, 30], [1504, 3]].slice(0, 3)), ...line(1, -.2, 5.6, 2, [[1508, 6], [1507, 9], [1505, 30]])];
        const plan = []; for (let t = 1; t < 14; t += 2.6) for (const [a, b, d] of [[0, 3, 0], [3, 0, .5], [1, 4, .25], [4, 1, .9], [2, 5, 1.3], [5, 2, 1.6]]) plan.push([t + d, a, b, 4]);
        return single({ seconds: 20, text: [[.3, 5, 'c', LOW, 17, 'A sea battle at normal speed']] })([new Window(Battle, ships, { group: 1, x: 1.2, y: -3.7 }, plan, FULL, { seed: 12 })]);
    },
};

// ---------------------------------------------------------------- film

const file = name => path.join(CACHE, `part_${name}.mp4`), CROWD = 5;
const ffmpeg = args => spawn('ffmpeg', ['-v', 'error', '-y', ...args], { cwd: 'C:/Windows/Fonts', stdio: ['pipe', 'inherit', 'inherit'] });      // cwd: font names need no path

async function render(name) {
    const { seconds, frame, text } = scenes[name](), out = new Uint32Array(W * H), bytes = Buffer.from(out.buffer);
    const draw = text.map(([from, to, x, y, size, words]) => `drawtext=fontfile=georgia.ttf:text='${words.replace(/[:,%]/g, '\\$&').replace(/'/g, '’')}':fontsize=${size * 2}:fontcolor=0xf0e6d2:box=1:boxcolor=0x1d1813@0.82:boxborderw=${Math.round(size * .9)}:x=${x === 'c' ? '(w-text_w)/2' : x * 2}:y=${y * 2}:enable='between(t,${from},${to})'`);
    const base = '[0]scale=1920:1080:flags=neighbor:out_color_matrix=bt709:out_range=tv,format=yuv420p,setparams=range=tv:colorspace=bt709:color_primaries=bt709:color_trc=bt709';
    const enc = ffmpeg(['-f', 'rawvideo', '-pix_fmt', 'rgba', '-s', `${W}x${H}`, '-r', String(FPS), '-i', '-', '-filter_complex', [base, ...draw].join(','), '-c:v', 'libx264', '-preset', 'medium', '-crf', '25', '-g', '600', '-pix_fmt', 'yuv420p', '-threads', '3', file(name)]);
    const end = new Promise((ok, no) => enc.on('close', c => c ? no(new Error(`ffmpeg: ${name}`)) : ok()));
    for (let i = 0; i < Math.round(seconds * FPS); ++i) { frame(out, i / FPS); if (!enc.stdin.write(Buffer.from(bytes))) await new Promise(ok => enc.stdin.once('drain', ok)); }
    enc.stdin.end(); await end;
}

async function main() {
    if (process.argv[2] === '--part') return render(process.argv[3]);
    const all = Object.keys(scenes), left = process.argv.length > 2 ? process.argv.slice(2) : all.slice();
    const work = async () => { for (let n; n = left.shift();) await new Promise((ok, no) => spawn(process.execPath, [__filename, '--part', n], { stdio: 'inherit' }).on('close', c => c ? no(new Error(n)) : ok())); };
    await Promise.all(Array.from({ length: CROWD }, work));
    const out = path.join(CACHE, 'ship_combat.mp4'), list = path.join(CACHE, 'ship_combat.txt');
    fs.writeFileSync(list, all.map(n => `file '${path.basename(file(n))}'`).join('\n'));
    const join = ffmpeg(['-f', 'concat', '-i', list, '-c', 'copy', '-movflags', '+faststart', out]);
    await new Promise((ok, no) => join.on('close', c => c ? no(new Error('join')) : ok()));
    console.log(out, (fs.statSync(out).size / 1e6).toFixed(1), 'MB');
}
module.exports = { art, water, W, H, FPS, scenes, Battle, Today };
if (require.main === module) main().catch(e => { console.error(e); process.exit(1); });
