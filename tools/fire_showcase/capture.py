"""Steps index.html at a fixed 60 Hz in headless Chrome and saves what it draws.

  capture.py still <out.png> [key=value ...]    one picture after `warm` simulated seconds
  capture.py video <out.mp4>                    the tour: close-up, dusk, game view, small fire
  capture.py game <out.png>                     the loop the game plays (data/effects/building_fire.png)
Keys: warm=6 w=1600 h=1000 grid=160 frames=1 every=3, and any field of the page's `state`.
frames > 1 writes <out>_00.png, <out>_01.png ... `every` steps apart.
Uses playwright if installed, else talks Chrome DevTools Protocol directly to an installed Chrome/Edge.
Needs ffmpeg for video, numpy and Pillow for game. Exits 1 on any WebGPU error.
"""
import base64, json, os, pathlib, shutil, socket, struct, subprocess, sys, tempfile, time, urllib.request

PAGE = pathlib.Path(__file__).with_name('index.html').as_uri()


def value(text):
    try:
        return json.loads(text)
    except ValueError:
        return text


class _CdpPage:
    """Minimal stdlib Chrome DevTools Protocol driver when playwright is unavailable."""
    def __init__(self, url, errors):
        self.errors = errors
        chrome = (shutil.which('chrome') or shutil.which('google-chrome') or shutil.which('chromium') or
                  next((p for p in (
                      r'C:\Program Files\Google\Chrome\Application\chrome.exe',
                      r'C:\Program Files (x86)\Google\Chrome\Application\chrome.exe',
                      r'C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe',
                      r'C:\Program Files\Microsoft\Edge\Application\msedge.exe',
                  ) if os.path.exists(p)), None))
        if not chrome:
            sys.exit('no Chrome/Edge executable found and playwright is not installed')
        self._tmp = tempfile.TemporaryDirectory()
        s = socket.socket()
        s.bind(('127.0.0.1', 0))
        port = s.getsockname()[1]
        s.close()
        self._proc = subprocess.Popen([
            chrome, '--headless=new', f'--remote-debugging-port={port}',
            f'--user-data-dir={self._tmp.name}', '--no-first-run', '--no-default-browser-check',
            '--enable-unsafe-webgpu', '--disable-gpu-sandbox', '--autoplay-policy=no-user-gesture-required',
            url
        ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        ws = None
        for _ in range(80):
            time.sleep(0.15)
            try:
                tabs = json.loads(urllib.request.urlopen(f'http://127.0.0.1:{port}/json', timeout=2).read())
                ws = next((t['webSocketDebuggerUrl'] for t in tabs if t.get('type') == 'page' and 'webSocketDebuggerUrl' in t), None)
                if ws:
                    break
            except Exception:
                pass
        if not ws:
            self.close()
            sys.exit('Chrome DevTools endpoint did not start')
        hostport, path = ws.split('ws://', 1)[1].split('/', 1)
        host, wport = hostport.split(':')
        self._sock = socket.create_connection((host, int(wport)), timeout=120)
        key = base64.b64encode(os.urandom(16)).decode()
        self._sock.sendall(f'GET /{path} HTTP/1.1\r\nHost: {hostport}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n'.encode())
        buf = b''
        while b'\r\n\r\n' not in buf:
            buf += self._sock.recv(4096)
        self._buf = buf.split(b'\r\n\r\n', 1)[1]
        self._mid = 0
        self._send('Runtime.enable')

    def _recv_exact(self, n):
        while len(self._buf) < n:
            chunk = self._sock.recv(131072)
            if not chunk:
                raise EOFError('CDP websocket closed')
            self._buf += chunk
        out, self._buf = self._buf[:n], self._buf[n:]
        return out

    def _recv_msg(self):
        chunks = []
        while True:
            b0, b1 = self._recv_exact(2)
            fin, op, ln = (b0 & 0x80) != 0, b0 & 0x0F, b1 & 0x7F
            if ln == 126:
                ln = struct.unpack('!H', self._recv_exact(2))[0]
            elif ln == 127:
                ln = struct.unpack('!Q', self._recv_exact(8))[0]
            data = self._recv_exact(ln)
            if op == 8:
                raise EOFError('CDP websocket closed')
            if op == 9:
                continue
            chunks.append(data)
            if fin:
                return json.loads(b''.join(chunks).decode())

    def _send(self, method, params=None):
        self._mid += 1
        mid = self._mid
        payload = json.dumps({'id': mid, 'method': method, 'params': params or {}}).encode()
        mask = os.urandom(4)
        hdr = bytearray([0x81])
        ln = len(payload)
        if ln < 126:
            hdr.append(0x80 | ln)
        elif ln < 65536:
            hdr.extend(struct.pack('!BH', 0x80 | 126, ln))
        else:
            hdr.extend(struct.pack('!BQ', 0x80 | 127, ln))
        hdr.extend(mask)
        self._sock.sendall(bytes(hdr) + bytes(payload[i] ^ mask[i & 3] for i in range(ln)))
        while True:
            msg = self._recv_msg()
            if msg.get('method') == 'Runtime.consoleAPICalled' and msg.get('params', {}).get('type') == 'error':
                self.errors.append(' '.join(str(a.get('value', a.get('description', ''))) for a in msg['params'].get('args', [])))
            elif msg.get('method') == 'Runtime.exceptionThrown':
                self.errors.append(str(msg['params'].get('exceptionDetails', {}).get('text', 'exception')))
            if msg.get('id') == mid:
                if 'error' in msg:
                    raise RuntimeError(msg['error'])
                return msg.get('result', {})

    def wait_ready(self, timeout=60):
        end = time.time() + timeout
        while time.time() < end:
            if self.evaluate('() => Boolean(window.fire)'):
                return
            msg = self.evaluate("() => document.getElementById('msg')?.textContent || ''")
            if msg:
                self.errors.append(msg)
                raise RuntimeError(msg)
            time.sleep(0.1)
        raise TimeoutError('window.fire did not start')

    def evaluate(self, fn_expr, arg=None):
        call = f'({fn_expr})({json.dumps(arg)})' if arg is not None else f'({fn_expr})()'
        r = self._send('Runtime.evaluate', {'expression': call, 'returnByValue': True, 'awaitPromise': True})
        if 'exceptionDetails' in r:
            raise RuntimeError(r['exceptionDetails'])
        return r.get('result', {}).get('value')

    def close(self):
        try:
            self._sock.close()
        except Exception:
            pass
        self._proc.terminate()
        try:
            self._proc.wait(timeout=5)
        except Exception:
            self._proc.kill()
        self._tmp.cleanup()


def main(mode, out, opts):
    errors = []
    take = {k: opts.pop(k, d) for k, d in dict(warm=6, w=1600, h=1000, grid=160, frames=1, every=3).items()}
    url = f"{PAGE}#capture&grid={take['grid']}"
    use_pw = False
    try:
        from playwright.sync_api import sync_playwright
        use_pw = True
    except ImportError:
        pass

    def run_with(page):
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

    if use_pw:
        with sync_playwright() as p:
            browser = p.chromium.launch(channel='chrome', headless=True)
            page = browser.new_page()
            page.on('console', lambda m: errors.append(m.text) if m.type == 'error' else None)
            page.on('pageerror', lambda e: errors.append(str(e)))
            page.goto(url)
            try:
                page.wait_for_function('window.fire', timeout=60000)
            except Exception:
                sys.exit('page did not start:\n' + '\n'.join(errors))
            run_with(page)
            browser.close()
    else:
        page = _CdpPage(url, errors)
        try:
            page.wait_ready(60)
            run_with(page)
        finally:
            page.close()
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


# The game's sheet: FRAMES cells of CELL_HI scaled to TILES (56, 28, 14, 7 px/tile; drawn 1.5x
# with premultiplied bilinear upscaling in gpu.wgsl so 60 FPS fits in the same GPU atlas footprint
# as the older 20 FPS 84 px/tile sheet). FigureLayer::set_building_fire cuts it with these numbers.
FRAMES, COLUMNS, CELL, ANCHOR = 150, 10, (252, 420), (84, 392)
TILES = (56, 28, 14, 7)
SCALE = 1.25    # an Anno house is about this much larger on its tiles than the one drawn here
FINER = 3       # pictures are taken this much larger than CELL (4.5x for tile 56), then averaged down
OVERLAP = 42    # frames (0.7 s at 60 Hz) over which the end of the loop fades into its start
SEARCH = 78     # candidate start frames (1.3 s) searched for the quietest loop seam


def game(out, page, set_state, step, shot):
    import io
    import numpy as np
    from PIL import Image
    size = (1140, 1920)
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
    for _ in range(FRAMES + OVERLAP + SEARCH):
        dark, grey = picture(2), picture(3)
        ground = grey[0, 0].mean()
        alpha = np.clip(1 - (grey - dark).mean(2) / ground, 0, 1)
        alpha = np.maximum(alpha, dark.max(2))
        shots.append(np.dstack([dark, alpha]))
        step(1)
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
    sheet_w = CELL[0] * TILES[0] // 84 * COLUMNS
    sheets = []
    for tile in TILES:
        w, h = CELL[0] * tile // 84, CELL[1] * tile // 84
        sheet = np.zeros((h * -(-FRAMES // COLUMNS), sheet_w, 4), np.uint8)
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
