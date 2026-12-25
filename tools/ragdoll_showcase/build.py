"""Bundle the interactive ragdoll showcase into one page that opens with a double click.

    python -I tools/ragdoll_showcase/build.py

Needs art.bin (pack_art.py) and the landscape pictures ground_r<turn>_z<zoom>.jpg in cache/ragdoll_showcase and writes
ragdoll.html there. The page holds original game art: never commit or publish it.
"""
import base64
import io
import json
import os

from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
CACHE = os.path.join(HERE, '..', '..', 'cache', 'ragdoll_showcase')


def ground(rot, zoom):
    out = io.BytesIO()
    Image.open(os.path.join(CACHE, f'ground_r{rot}_z{zoom}.jpg')).save(out, 'webp', quality=82)
    return 'data:image/webp;base64,' + base64.b64encode(out.getvalue()).decode()


def main():
    with open(os.path.join(CACHE, 'art.bin'), 'rb') as f:
        art = base64.b64encode(f.read()).decode()
    data = json.dumps({'art': art, 'ground': [[ground(r, z) for z in range(3)] for r in range(4)]})
    page = open(os.path.join(HERE, 'index.html'), encoding='utf-8').read()
    code = {n: open(os.path.join(HERE, n), encoding='utf-8').read() for n in ('ragdoll.js', 'blood.js', 'stage.js')}
    code['data.js'] = f'const DATA = {data};'
    for name, text in code.items():
        tag = f'<script src="{name}"></script>'
        assert page.count(tag) == 1 and '</script' not in text, name
        page = page.replace(tag, f'<script>\n{text}\n</script>')
    out = os.path.normpath(os.path.join(CACHE, 'ragdoll.html'))
    with open(out, 'w', encoding='utf-8', newline='\n') as f:
        f.write(page)
    print(out, f'{os.path.getsize(out) / 1e6:.1f} MB')


if __name__ == '__main__':
    main()
