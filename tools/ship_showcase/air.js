// Fire and smoke as a flow of hot gas in the plane of the picture (showcase): a fireball that swells, rolls up into a
// cloud, cools to soot and drifts off, all out of one simulation, so nothing changes in steps.
//
// Lengths in cells, times in seconds. Heat 1 = bright orange; soot is black smoke, haze the light smoke of powder and dust.
'use strict';
const EDGE = 48;                            // cells of air around the picture, so that nothing stops at its border
const clamp = (v, lo, hi) => v < lo ? lo : v > hi ? hi : v;

class Air {
    /** For a picture of W x H pixels with one cell every `cell` pixels; `s` = pixels per px0. */
    constructor(W, H, cell, s) {
        this.W = W; this.H = H; this.cell = cell; this.s = s; this.nx = Math.ceil(W / cell) + 2 * EDGE; this.ny = Math.ceil(H / cell) + 2 * EDGE;
        const n = this.nx * this.ny;
        for (const f of ['u', 'v', 'p', 'swell', 'heat', 'soot', 'haze', 'a', 'b', 'c', 'curl', 'lo', 'floor']) this[f] = new Float32Array(n);
        this.floor.fill(1); this.time = 0; this.box = null;
        // A tile of swirls stirs the hot gas; it is what gives the flames their tongues.
        const T = this.T = 128, w = Array.from({ length: 40 }, (_, i) => { const r = q => { const v = Math.sin(i * 127.1 + q * 311.7) * 43758.5453; return v - Math.floor(v); }, a = Math.round(r(1) * 22 - 11), b = Math.round(r(2) * 22 - 11); return [a, b, r(3) * 6.28, 1 / (1.5 + Math.hypot(a, b))]; });
        this.eddy = new Float32Array(T * T);
        for (let y = 0; y < T; ++y) for (let x = 0; x < T; ++x) { let v = 0; for (const [a, b, f, g] of w) v += g * Math.sin((a * x + b * y) / T * 2 * Math.PI + f); this.eddy[y * T + x] = v; }
    }
    /** Gas around the picture point (x, y), `r` pixels wide: heat, soot and haze reach at least the given strength; `vx, vy` pixels/s; `swell` 1/s. */
    puff(x, y, r, { heat = 0, soot = 0, haze = 0, vx = 0, vy = 0, swell = 0, rough = .5 }) {
        const { nx, ny, cell, eddy, T } = this, X = x / cell + EDGE, Y = y / cell + EDGE, R = Math.max(r / cell, .8), x0 = Math.max(2, Math.floor(X - R)), x1 = Math.min(nx - 3, Math.ceil(X + R)), y0 = Math.max(2, Math.floor(Y - R)), y1 = Math.min(ny - 3, Math.ceil(Y + R)), k = 9 / Math.max(R, 4), o = Math.floor(this.time * 53);
        if (x0 > x1 || y0 > y1) return;
        for (let j = y0; j <= y1; ++j) for (let i = x0; i <= x1; ++i) {
            const n = eddy[((Math.floor(j * k + o) % T + T) % T) * T + (Math.floor(i * k + 2 * o) % T + T) % T], d = Math.hypot(i - X, j - Y) / R + rough * .45 * n;
            if (d >= 1) continue;
            const f = Math.min(1, 2.2 * (1 - d)) * (1 + rough * .3 * (n - .4)), q = j * nx + i;
            if (heat * f > this.heat[q]) this.heat[q] = heat * f;
            if (soot * f > this.soot[q]) this.soot[q] = soot * f;
            if (haze * f > this.haze[q]) this.haze[q] = haze * f;
            if (vx || vy) { this.u[q] += (vx / cell - this.u[q]) * f * .6; this.v[q] += (vy / cell - this.v[q]) * f * .6; }
            if (swell) this.swell[q] = Math.max(this.swell[q], swell * f);
        }
        const b = this.box || (this.box = [nx, ny, 0, 0]); b[0] = Math.min(b[0], x0); b[1] = Math.min(b[1], y0); b[2] = Math.max(b[2], x1); b[3] = Math.max(b[3], y1);
    }
    /** The sea keeps the gas above the picture row `y` for `w` pixels around x. */
    surface(x, y, w) {
        const { nx, ny, cell, floor } = this;
        for (let j = Math.max(0, Math.floor(y / cell) + EDGE); j < ny; ++j) for (let i = Math.max(0, Math.floor((x - w) / cell) + EDGE); i <= Math.min(nx - 1, (x + w) / cell + EDGE); ++i) floor[j * nx + i] = Math.min(floor[j * nx + i], Math.max(0, 1 - .12 * (j - y / cell - EDGE)));
    }
    step(dt) {
        this.time += dt;
        if (!this.box) return;
        const { nx, ny, u, v, p, heat, soot, haze, swell, curl, a, b, c, s, cell, eddy, T, floor } = this, M = 14;
        const x0 = Math.max(2, this.box[0] - M), y0 = Math.max(2, this.box[1] - M), x1 = Math.min(nx - 3, this.box[2] + M), y1 = Math.min(ny - 3, this.box[3] + M), k = s / cell;
        const drift = Math.floor(this.time * 9), wind = 13 * k;
        // Hot gas rises, swirls stay alive, the hottest is stirred.
        for (let j = y0; j <= y1; ++j) for (let i = x0, q = j * nx + x0; i <= x1; ++i, ++q) curl[q] = (v[q + 1] - v[q - 1] - u[q + nx] + u[q - nx]) / 2;
        for (let j = y0; j <= y1; ++j) for (let i = x0, q = j * nx + x0; i <= x1; ++i, ++q) {
            const h = heat[q], m = Math.min(1, h + soot[q] + haze[q]); if (m < .004) { u[q] *= 1 - 2 * dt; v[q] *= 1 - 2 * dt; continue; }
            const gx = (Math.abs(curl[q + 1]) - Math.abs(curl[q - 1])) / 2, gy = (Math.abs(curl[q + nx]) - Math.abs(curl[q - nx])) / 2, l = Math.sqrt(gx * gx + gy * gy) + 1e-3, w = curl[q] * 3.2 * m;
            const e = (j * 3 + drift * 5 & T - 1) * T, f = (i * 3 + drift * 2) & T - 1, stir = (210 * Math.min(h, 1.2) + 85 * m) * k;
            const ex = eddy[e + (f + 1 & T - 1)] - eddy[e + (f - 1 & T - 1)], ey = eddy[(e + T) % (T * T) + f] - eddy[(e - T + T * T) % (T * T) + f];
            u[q] += dt * (gy / l * w + ey * stir + (wind - u[q]) * .5 * m); v[q] += dt * (-gx / l * w - ex * stir - (430 * Math.min(h, 1.3) + 26 * (soot[q] + haze[q])) * k - v[q] * .35);
        }
        for (let j = y0; j <= y1; ++j) for (let i = x0, q = j * nx + x0; i <= x1; ++i, ++q) if (floor[q] < 1 && v[q] > 0) v[q] *= floor[q];
        // No gas is lost: pressure, warm from the last step.
        for (let j = y0; j <= y1; ++j) for (let i = x0, q = j * nx + x0; i <= x1; ++i, ++q) c[q] = (u[q + 1] - u[q - 1] + v[q + nx] - v[q - nx]) / 2 - swell[q];
        for (let it = 0; it < 16; ++it) for (let red = 0; red < 2; ++red) for (let j = y0; j <= y1; ++j) for (let i = x0 + (x0 + j + red & 1), q = j * nx + i; i <= x1; i += 2, q += 2) p[q] += 1.72 * ((p[q - 1] + p[q + 1] + p[q - nx] + p[q + nx] - c[q]) / 4 - p[q]);
        for (let j = y0; j <= y1; ++j) for (let i = x0, q = j * nx + x0; i <= x1; ++i, ++q) { u[q] -= (p[q + 1] - p[q - 1]) / 2; v[q] -= (p[q + nx] - p[q - nx]) / 2; swell[q] = 0; }
        // Everything moves along.
        const back = (f, out) => { for (let j = y0; j <= y1; ++j) f.set(out.subarray(j * nx + x0, j * nx + x1 + 1), j * nx + x0); };
        const move = (f, out, sharp) => {
            for (let j = y0; j <= y1; ++j) for (let i = x0, q = j * nx + x0; i <= x1; ++i, ++q) {
                const X = clamp(i - dt * u[q], 1, nx - 3), Y = clamp(j - dt * v[q], 1, ny - 3), I = X | 0, J = Y | 0, s = X - I, t = Y - J, o = J * nx + I;
                const A = f[o], B = f[o + 1], C = f[o + nx], D = f[o + nx + 1];
                let w = (A + (B - A) * s) * (1 - t) + (C + (D - C) * s) * t;
                if (sharp && (A || B || C || D)) {        // cubic along both axes, kept between the neighbours
                    const h = (a, b, c, d, x) => b + .5 * x * (c - a + x * (2 * a - 5 * b + 4 * c - d + x * (3 * (b - c) + d - a)));
                    const r = o - nx, g = o + nx, n = Math.min(o + 2 * nx, (ny - 1) * nx + I);
                    const z = h(h(f[r - 1], f[r], f[r + 1], f[r + 2], s), h(f[o - 1], A, B, f[o + 2], s), h(f[g - 1], C, D, f[g + 2], s), h(f[n - 1], f[n], f[n + 1], f[n + 2], s), t);
                    w = clamp(z, Math.min(A, B, C, D), Math.max(A, B, C, D));
                }
                out[q] = w;
            }
        };
        move(v, b); move(u, a); back(v, b); back(u, a);
        for (const f of [heat, soot, haze]) { move(f, a, true); back(f, a); }
        // Fire cools fast while it is bright, and what cools turns to soot. Smoke thins out.
        let bx = nx, by = ny, ex = 0, ey = 0;
        for (let j = y0; j <= y1; ++j) for (let i = x0, q = j * nx + x0; i <= x1; ++i, ++q) {
            const h = heat[q], cool = Math.min(h, dt * (.75 + .95 * h + .4 * h * h) * clamp(1 + .55 * eddy[(j * 5 + drift & T - 1) * T + (i * 5 & T - 1)], .3, 2.2));
            heat[q] = h - cool; soot[q] = soot[q] * (1 - .55 * dt) + (h > .1 && h < .62 ? cool * .75 : 0) - .03 * dt; if (soot[q] < 0) soot[q] = 0;
            haze[q] = haze[q] * (1 - 1.1 * dt) - .03 * dt; if (haze[q] < 0) haze[q] = 0;
            if (heat[q] + soot[q] + haze[q] > .006) { if (i < bx) bx = i; if (i > ex) ex = i; if (j < by) by = j; if (j > ey) ey = j; }
        }
        this.box = ex ? [bx, by, ex, ey] : null;
        if (!this.box) for (const f of [u, v, p, heat, soot, haze]) f.fill(0);
    }
    /**
     * Lays fire and smoke over `rgb` (3 floats a pixel, 0 .. 255). `front(q)` = 0 .. 1, how much of the gas is in front of
     * what is drawn at pixel q.
     */
    paint(rgb, front) {
        if (!this.box) return;
        const { W, H, nx, cell, heat, soot, haze, lo, a } = this, [bx, by, ex, ey] = this.box;
        // Light falls on the smoke from the upper right, as on everything in the game, and from the fire inside it.
        const x0 = Math.max(2, bx - 6), x1 = Math.min(nx - 3, ex + 6), y0 = Math.max(2, by - 6), y1 = Math.min(this.ny - 3, ey + 6);
        for (let j = y0; j <= y1; ++j) for (let q = j * nx + x0; q <= j * nx + x1; ++q) { lo[q] = soot[q] + haze[q]; a[q] = Math.max(0, heat[q] - .2); }
        const blur = (f, r, rate) => { for (let n = 0; n < r; ++n) { for (let j = y0; j <= y1; ++j) { for (let q = j * nx + x0 + 1; q <= j * nx + x1; ++q) f[q] += (f[q - 1] - f[q]) * rate; for (let q = j * nx + x1 - 1; q >= j * nx + x0; --q) f[q] += (f[q + 1] - f[q]) * rate; } for (let j = y0 + 1; j <= y1; ++j) for (let q = j * nx + x0; q <= j * nx + x1; ++q) f[q] += (f[q - nx] - f[q]) * rate; for (let j = y1 - 1; j >= y0; --j) for (let q = j * nx + x0; q <= j * nx + x1; ++q) f[q] += (f[q + nx] - f[q]) * rate; } };
        blur(lo, 1, .55); blur(a, 2, .82);
        const at = (f, o, s, t) => (f[o] + (f[o + 1] - f[o]) * s) * (1 - t) + (f[o + nx] + (f[o + nx + 1] - f[o + nx]) * s) * t;
        for (let y = Math.max(0, (y0 - EDGE) * cell); y < Math.min(H, (y1 - EDGE) * cell); ++y) for (let x = Math.max(0, (x0 - EDGE) * cell); x < Math.min(W, (x1 - EDGE) * cell); ++x) {
            const X = (x + .5) / cell + EDGE - .5, Y = (y + .5) / cell + EDGE - .5, I = X | 0, J = Y | 0, s = X - I, t = Y - J, o = J * nx + I, S = at(soot, o, s, t), L = at(haze, o, s, t), h = at(heat, o, s, t);
            if (S + L + h < .008) continue;
            const q = 3 * (y * W + x), f = front(y * W + x); if (f <= 0) continue;
            // The hottest gas hides what is in it; elsewhere the wreck shows through where it is nearer.
            const see = f + (1 - f) * clamp(1.5 * h - .35, 0, 1), d = 1.5 * S + 1.7 * L, smoke = (1 - Math.exp(-d)) * see;
            const g = o + 2 - 3 * nx, side = clamp(.7 + 2.4 * (at(lo, o, s, t) - at(lo, g < 0 ? o : g, s, t)), .3, 1.35), glow = at(a, o, s, t), m = L / (S + L + 1e-4);
            const r = (84 + 118 * m) * side + 250 * glow, e = (79 + 112 * m) * side + 104 * glow, b = (75 + 104 * m) * side + 26 * glow;
            rgb[q] += (r - rgb[q]) * smoke; rgb[q + 1] += (e - rgb[q + 1]) * smoke; rgb[q + 2] += (b - rgb[q + 2]) * smoke;
            if (h > .1) {
                // Billows: bright where the gas is hotter than around it, dark red in the folds between.
                const v = h + 1.15 * (h - .2 - glow) * clamp(1.6 - .6 * h, .3, 1), k = clamp((h - .1) / .3, 0, 1), fire = k * k * (3 - 2 * k) * see * .97, w = clamp((v - .22) / .6, 0, 1), y2 = clamp((v - .8) / .7, 0, 1);
                const R = 96 + 172 * w, G = 22 + 126 * w + 102 * y2, B = 10 + 26 * w + 165 * y2 * y2;
                rgb[q] += (R - rgb[q]) * fire; rgb[q + 1] += (G - rgb[q + 1]) * fire; rgb[q + 2] += (B - rgb[q + 2]) * fire;
            }
        }
    }
}
module.exports = { Air };
