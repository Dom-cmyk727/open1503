"""Pack the sprites the ship combat showcase needs, read from the local Anno 1503 install.

    python -I tools/ship_showcase/pack_art.py <game_dir>

Writes cache/ship_showcase/art.bin in the format of tools/ragdoll_showcase/pack_art.py.
It holds original game art, so it stays in the git-ignored cache folder: never commit or publish it.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'ragdoll_showcase'))
import pack_art  # noqa: E402

SHIPS = {1501: 'Large warship', 1502: 'Small trading ship', 1503: 'Large trading ship', 1504: 'Small warship',
         1505: 'Medium trading ship', 1506: 'Medium warship', 1507: 'Large pirate ship', 1508: 'Small pirate ship'}

if __name__ == '__main__':
    pack_art.main(sys.argv[1], {}, SHIPS | {1539: 'ball', 1580: 'muzzle'}, 'ship_showcase')
