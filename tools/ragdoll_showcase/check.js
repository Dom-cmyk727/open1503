// Self-check of the ragdoll engine and its blood, about 30 s: node tools/ragdoll_showcase/check.js (needs art.bin of pack_art.py).
//  - The first picture and shadow of a fall are the game's own, pixel for pixel, at all three zoom steps, in all four view
//    turns and for all 16 directions a soldier can look in (the pictures only know 8).
//  - Every body flies away from the blow, comes to rest, and the same soldier is thrown least by a melee blow, further by a
//    shot and furthest by a cannon.
//  - Blood and gore change neither the fall nor its first picture, and leave nothing behind when switched off. A melee kill
//    costs one limb, a cannon one to three, a shot none; every limb comes to rest, and the hand that holds the weapon stays.
'use strict';
const assert = require('assert'), fs = require('fs'), path = require('path'), K = require('./ragdoll.js'), S = require('./stage.js');
const { GORE } = require('./blood.js');
const bin = fs.readFileSync(path.join(__dirname, '..', '..', 'cache', 'ragdoll_showcase', 'art.bin'));
const art = new K.Art(bin.buffer.slice(bin.byteOffset, bin.byteOffset + bin.length));

/** The pixels of a picture by their place around its anchor. */
const spots = im => { const o = new Map(); im.px.forEach((v, q) => { if (v) o.set(`${q % im.w - im.ax},${Math.floor(q / im.w) - im.ay}`, v); }); return o; };
let pictures = 0, falls = 0;
for (const kind of [700, 701, 702, 703, 704, 708, 709, 713]) for (const act of [S.IDLE, S.WALK, S.ATTACK]) {
    const i = act === S.IDLE ? 0 : 6, ref = (kind + act) & 7, colour = S.COLOURS[0];
    let first;
    for (const group of [0, 1, 2]) {
        const body = K.carve(art, kind, act, i, group, ref, colour, first), shadow = art.frame(kind, act, group, ref, i, 0, true);
        first = first || body;
        const got = K.photo(body, new K.Ragdoll(first.rig, 3.2, 1.7, ref * 2, 'ranged', [1, 0], 5), 0, 0, shadow);
        assert.deepStrictEqual(spots(got.body), spots(art.frame(kind, act, group, ref, i, colour)), `first picture of ${kind}/${act}, zoom ${group}`);
        assert.strictEqual(got.shadow, shadow);
        ++pictures;
    }
    for (let a = 0; a < 4; ++a) {
        const far = ['melee', 'ranged', 'cannon'].map(hit => {
            const fall = K.Ragdoll.aim(first.rig, 0, 0, ref * 2, hit, [Math.cos(a * Math.PI / 2), Math.sin(a * Math.PI / 2)], a + kind);
            ++falls;
            assert(fall.done && fall.poses.every(p => p.joints.flat().every(Number.isFinite)));
            return fall.thrown();
        });
        assert(far[0] > .1 && far[0] < far[1] && far[1] < far[2], `throws of ${kind}/${act}, blow ${a}: ${far.map(v => v.toFixed(2))}`);
    }
}
[700, 701, 702, 703, 704, 708, 709, 713].forEach((kind, n) => {
    const stage = new S.Stage(art, []), dir = 2 * n + 1;
    const man = { kind, act: S.ATTACK, dir, side: 0, x: 1.3, y: .4, id: 1, since: 0, dead: { t: 0, lands: 400, hit: 'ranged', dir: [1, 0], seed: 5 } };
    for (let rot = 0; rot < 4; ++rot) for (const group of [0, 1, 2]) {
        const { fall, body, i, ref } = stage.fallOf(man, rot, group);
        assert.deepStrictEqual(spots(K.photo(body, fall, 0, rot, null).body), spots(art.frame(kind, man.act, group, ref, i, S.COLOURS[0])), `first picture of ${kind} looking in direction ${dir}, view ${rot}, zoom ${group}`);
        ++pictures;
    }
});

let limbs = 0;
const ground = [0, 1, 2, 3].map(() => [0, 1, 2].map(() => ({ w: 8, h: 8, px: new Uint32Array(64).fill(0xff62bfe8) })));
[700, 701, 702, 703, 704, 708, 709, 713].forEach((kind, n) => ['melee', 'ranged', 'cannon'].forEach((hit, h) => {
    for (let seed = 0; seed < 4; ++seed) {
        const stage = new S.Stage(art, ground), rot = seed & 3, group = (seed + n) % 3, W = 700, H = 420, act = [S.IDLE, S.WALK, S.ATTACK][(seed + h) % 3], what = `${hit} kill of ${kind}, seed ${seed}`;
        const man = { kind, act, dir: 3 * seed + n & 15, side: 0, x: 0, y: 0, id: 1, since: 0, dead: { t: 0, lands: 400, hit, dir: [Math.cos(seed + h), Math.sin(seed + h)], seed } }, world = { now: 0, men: [man], shots: [] };
        const paint = (ms, blood) => { const px = new Uint32Array(W * H); world.now = 400 + ms; stage.paint(px, W, H, world, { rot, group }, true, 4, blood); return Buffer.from(px.buffer); };
        const plain = [0, 300, 2500].map(ms => paint(ms, false)), { fall } = stage.fallOf(man, rot, group), before = JSON.stringify(fall.poses.map(p => [...p.m]));
        const first = paint(0, true), early = paint(300, true), late = paint(2500, true), { gore } = stage.fallOf(man, rot, group, true), [least, most] = GORE[hit].limbs;
        assert(first.equals(plain[0]), `first picture with blood: ${what}`);
        assert(!early.equals(plain[1]) && !late.equals(plain[2]), `no blood: ${what}`);
        assert(paint(2500, false).equals(plain[2]) && paint(2500, true).equals(late), `switched off and on while he lies there: ${what}`);
        assert(!paint(15000, true).equals(paint(15000, false)) && paint(21000, true).equals(paint(21000, false)), `blood that outlasts the body and soaks away: ${what}`);
        assert([0, 300, 2500].every((ms, i) => paint(ms, false).equals(plain[i])) && JSON.stringify(fall.poses.map(p => [...p.m])) === before, `blood changed the fall: ${what}`);
        assert(gore.cuts.length >= least && gore.cuts.length <= most && gore.limbs.every(l => l.done && l.poses.every(p => p.m.every(Number.isFinite))), `limbs: ${what}`);
        assert(hit === 'cannon' || !fall.grip || !gore.cuts.some(c => c.joints.includes(fall.grip.ha)), `weapon hand: ${what}`);
        limbs += gore.cuts.length;
    }
}));
console.log(`ok: ${pictures} first pictures exact, ${falls} falls in order, ${limbs} limbs off in 96 kills`);
