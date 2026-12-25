"""Pack the sprites the ragdoll showcase needs, read from the local Anno 1503 install.

    python -I tools/ragdoll_showcase/pack_art.py <game_dir>

Writes cache/ragdoll_showcase/art.bin: u32 header length, JSON header, original frame bytes.
It holds original game art, so it stays in the git-ignored cache folder: never commit or publish it.
"""
import json
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import figuren  # noqa: E402

FOOT = {700: 'Pikeman', 701: 'Archer', 702: 'Lancer', 703: 'Musketeer', 704: 'Swordsman',
        708: 'Marksman', 709: 'Crossbowman', 713: 'Gun crew'}
ACTS = {0x00: 'idle', 0x04: 'walk', 0x0c: 'attack', 0x11: 'die'}
OTHER = {710: 'Field cannon', 1539: 'ball', 1580: 'muzzle', 1586: 'arrow'}


class Volumes:
    """Byte ranges of a zoom group's concatenated Figuren<g><part>.dat files."""

    def __init__(self, game):
        self.parts = {}
        for g in range(3):
            pos, part = 0, 0
            while os.path.exists(p := os.path.join(game, f'Figuren{g}{part:02}.dat')):
                self.parts.setdefault(g, []).append((p, pos, os.path.getsize(p)))
                pos += os.path.getsize(p)
                part += 1

    def read(self, group, off, length):
        out = b''
        for path, pos, size in self.parts[group]:
            a, b = max(off, pos), min(off + length, pos + size)
            if a < b:
                with open(path, 'rb') as f:
                    f.seek(a - pos)
                    out += f.read(b - a)
        assert len(out) == length
        return out


def main(game, foot=FOOT, other=OTHER, folder='ragdoll_showcase'):
    buf = open(os.path.join(game, 'FigurenHeader.dat'), 'rb').read()
    vols, blob, kinds = Volumes(game), bytearray(), {}
    p, end = 32, 32 + struct.unpack_from('<I', buf, 28)[0]
    while p < end:
        size, _, kind = struct.unpack_from('<III', buf, p + 12)
        if kind in foot or kind in other:
            e = figuren.entry(buf[p + 16:p + 16 + size])
            sets = {}
            for g in e['gfx']:
                act = struct.unpack_from('<H', g['prefix'], 0)[0]
                if not g['sets'] or act in sets or (kind in foot and act not in ACTS):
                    continue
                n, fpf, ms = len(g['sets'][0]['frames']), 1, 90
                for name, r in g['records']:
                    if name == 'ANIM' and len(r) >= 8:  # same reading as FigureLayer::decode_anim
                        w0, w1 = struct.unpack_from('<II', r, 0)
                        fpf = w0 >> 16 if 1 <= w0 >> 16 <= n and n % (w0 >> 16) == 0 else fpf
                        ms = w1 & 0xffff if 30 <= w1 & 0xffff <= 2000 else ms

                def frames(group_sets):
                    out = []
                    for s in sorted(group_sets, key=lambda s: s['group']):
                        row = []
                        for f in s['frames']:
                            data = vols.read(s['group'], f['offset'], f['length'])
                            row.append([f['width'], f['height'], f['ax'], f['ay'], len(blob), len(data),
                                        figuren.cstr(f['format']).decode(), f['palette']])
                            blob.extend(data)
                        out.append(row)
                    return out
                sets[act] = {'facings': n // fpf, 'fpf': fpf, 'ms': ms, 'frames': frames(g['sets']),
                             'shadow': frames(g['shadow']['sets']) if g['shadow'] else None}
            kinds[kind] = {'name': (foot | other)[kind], 'foot': kind in foot, 'sets': sets,
                           'pal': [[c for rgb in t['rgb'] for c in rgb] for t in e['palettes']]}
        p += 16 + size
    missing = sorted((set(foot) | set(other)) - set(kinds))
    if missing:
        sys.exit(f'not in this install: {missing}')
    head = json.dumps(kinds, separators=(',', ':')).encode()
    out = os.path.join(ROOT, 'cache', folder, 'art.bin')
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, 'wb') as f:
        f.write(struct.pack('<I', len(head)) + head + blob)
    print(out, f'{os.path.getsize(out) / 1e6:.1f} MB,', len(kinds), 'kinds')


if __name__ == '__main__':
    main(sys.argv[1])
