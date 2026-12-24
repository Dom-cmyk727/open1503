"""Steps index.html at a fixed 60 Hz in headless Chrome and saves what it draws.

  capture.py still <out.png> [key=value ...]    one picture after `warm` simulated seconds
  capture.py video <out.mp4>                    the tour: close-up, dusk, game view, small fire
  capture.py game <out.png>                     the loop the game plays (data/effects/building_fire.png)
Keys: warm=6 w=1600 h=1000 grid=160 frames=1 every=3, and any field of the page's `state`.
frames > 1 writes <out>_00.png, <out>_01.png ... `every` steps apart.
Needs playwright (with an installed Chrome), ffmpeg for video, numpy and Pillow for game. Exits 1 on any WebGPU error.
"""
import base64, json, pathlib, subprocess, sys
from playwright.sync_api import sync_playwright

PAGE = pathlib.Path(__file__).with_name('index.html').as_uri()


def value(text):
    try:
        return json.loads(text)
    except ValueError:
        return text


def main(mode, out, opts):
    errors = []
    take = {k: opts.pop(k, d) for k, d in dict(warm=6, w=1600, h=1000, grid=160, frames=1, every=3).items()}
    with sync_playwright() as p:
        browser = p.chromium.launch(channel='chrome', headless=True)
        page = browser.new_page()
        page.on('console', lambda m: errors.append(m.text) if m.type == 'error' else None)
        page.on('pageerror', lambda e: errors.append(str(e)))
        page.goto(f"{PAGE}#capture&grid={take['grid']}")
        try:
            page.wait_for_function('window.fire', timeout=60000)
        except Exception:
            sys.exit('page did not start:\n' + '\n'.join(errors))

        def set_state(**kw):
            page.evaluate('s => Object.assign(fire.state, s)', kw)

        def step(n):
            while n > 0:
                page.evaluate('async n => { fire.step(n); await fire.wait(); }', min(n, 20))
                n -= 20

        def shot(kind='image/png'):
            return base64.b64decode(page.evaluate('t => fire.shot(t)', kind).split(',', 1)[1])

        page.evaluate('([w, h]) => fire.resize(w, h)', [take['w'], take['h']])
        set_state(**opts)
        if mode == 'still':
            step(int(take['warm'] * 60))
            for i in range(take['frames']):
                path = out if take['frames'] == 1 else out.with_name(f'{out.stem}_{i:02}{out.suffix}')
                path.write_bytes(shot())
                step(take['every'])
        elif mode == 'video':
            video(out, take, set_state, step, shot)
        else:
            game(out, page, set_state, step, shot)
        browser.close()
    if errors:
        sys.exit('\n'.join(dict.fromkeys(errors)))


def video(out, take, set_state, step, shot):
    enc = subprocess.Popen(['ffmpeg', '-y', '-loglevel', 'error', '-f', 'image2pipe', '-framerate', '60', '-c:v', 'mjpeg', '-i', '-',
                            '-c:v', 'libx264', '-crf', '21', '-preset', 'slow', '-pix_fmt', 'yuv420p', '-movflags', '+faststart', str(out)],
                           stdin=subprocess.PIPE)

    def roll(seconds, move=lambda u: {}):
        n = int(seconds * 60)
        for i in range(n):
            set_state(**move(i / n))
            step(1)
            enc.stdin.write(shot('image/jpeg'))

    ease = lambda u: u * u * (3 - 2 * u)
    roll(9, lambda u: dict(yaw=0.98 - 0.5 * ease(u), pitch=0.2 + 0.12 * ease(u), dist=27 - 7 * ease(u)))
    set_state(light='dusk')
    roll(6, lambda u: dict(yaw=0.48 + 0.9 * ease(u), pitch=0.32 - 0.2 * ease(u), dist=20 + 4 * u))
    set_state(light='day', view='game', tile=168)
    roll(5)
    set_state(tile=84)
    roll(5)
    set_state(size='small', tile=168)
    step(300)
    roll(5)
    enc.stdin.close()
    if enc.wait():
        sys.exit('ffmpeg failed')


# The game's sheet: FRAMES cells of CELL pixels, COLUMNS a row, for tiles 84 pixels wide; under them the same for 42, 20 and 10.
# FigureLayer::set_building_fire cuts it with the same numbers. ANCHOR is the foot of the flames in a cell.
FRAMES, COLUMNS, CELL, ANCHOR = 60, 10, (252, 420), (84, 392)
SCALE = 1.25    # an Anno house is about this much larger on its tiles than the one drawn here
FINER = 4       # pictures are taken this much larger, then averaged down
OVERLAP = 14    # frames over which the end of the loop fades into its start


def game(out, page, set_state, step, shot):
    import io
    import numpy as np
    from PIL import Image
    size = (1520, 2560)
    left, top = size[0] // 2 + (round(12 * SCALE) - ANCHOR[0]) * FINER, size[1] // 2 + (round(66 * SCALE) - ANCHOR[1]) * FINER
    cell = np.s_[top:top + CELL[1] * FINER, left:left + CELL[0] * FINER]
    page.evaluate('([w, h]) => fire.resize(w, h)', size)
    set_state(view='game', size='medium', light='day', wind=1.2, tile=84 * SCALE * FINER)

    def picture(flat):
        set_state(flat=flat)
        rgb = np.asarray(Image.open(io.BytesIO(shot())).convert('RGB'), np.float32) / 255
        return rgb[cell].reshape(CELL[1], FINER, CELL[0], FINER, 3).mean((1, 3))

    # Black and grey behind the same moment give colour and opacity. Straight alpha cannot glow, so opacity covers the light.
    step(540)
    shots = []
    for _ in range(FRAMES + OVERLAP + 26):
        dark, grey = picture(2), picture(3)
        ground = grey[0, 0].mean()
        alpha = np.clip(1 - (grey - dark).mean(2) / ground, 0, 1)
        alpha = np.maximum(alpha, dark.max(2))
        shots.append(np.dstack([dark, alpha]))
        step(3)
    # The loop starts where its end looks most alike.
    small = np.array([s[::6, ::6] for s in shots])
    gap = [np.abs(small[i:i + OVERLAP] - small[i + FRAMES:i + FRAMES + OVERLAP]).mean() for i in range(len(shots) - FRAMES - OVERLAP + 1)]
    first = int(np.argmin(gap))
    loop = shots[first:first + FRAMES]
    for i in range(OVERLAP):
        u = i / OVERLAP
        u = u * u * (3 - 2 * u)
        loop[i] = u * loop[i] + (1 - u) * shots[first + FRAMES + i]
    # Smoke leaves the cell softly instead of being cut off.
    x, y = np.arange(CELL[0]) + 0.5, np.arange(CELL[1]) + 0.5
    ramp = lambda d, n: np.clip(d / n, 0, 1) ** 2 * (3 - 2 * np.clip(d / n, 0, 1))
    soft = (ramp(x, 24) * ramp(CELL[0] - x, 100) * ramp(y, 200)[:, None])[..., None]
    sheets = []
    for tile in (84, 42, 20, 10):
        w, h = CELL[0] * tile // 84, CELL[1] * tile // 84
        sheet = np.zeros((h * -(-FRAMES // COLUMNS), CELL[0] * COLUMNS, 4), np.uint8)
        for i, cell in enumerate(loop):
            bands = [np.asarray(Image.fromarray((cell * soft)[..., b]).resize((w, h), Image.BOX)) for b in range(4)]
            c = np.dstack(bands)
            c[..., :3] = np.clip(c[..., :3] / np.maximum(c[..., 3:], 1e-4), 0, 1)
            c = np.round(c * 255).astype(np.uint8)
            c[c[..., 3] < 3] = 0
            top, left = i // COLUMNS * h, i % COLUMNS * w
            sheet[top:top + h, left:left + w] = c
        sheets.append(sheet)
    Image.fromarray(np.vstack(sheets)).save(out, optimize=True)
    print(f'loop from {first}, seam {gap[first]:.4f} of {max(gap):.4f}, {out.stat().st_size} bytes')


if __name__ == '__main__':
    if len(sys.argv) < 3 or sys.argv[1] not in ('still', 'video', 'game'):
        sys.exit(__doc__)
    main(sys.argv[1], pathlib.Path(sys.argv[2]), {k: value(v) for k, v in (a.split('=', 1) for a in sys.argv[3:])})
