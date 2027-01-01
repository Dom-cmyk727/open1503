"""Entries of Anlagen.dat for the reference tools (tools/fisher_ref.py), read with tools/figuren.py.

parse_anlagen(root) -> [entry], each with its 'id' and its records in file order;
record_of(entry, name) -> payload of the first record of that name, b'' without one.
"""
import os
import struct
import sys
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import figuren  # noqa: E402  (tools/figuren.py, the reference reader of this file format)


def parse_anlagen(root):
    buf = (Path(root) / 'Anlagen.dat').read_bytes()
    if len(buf) < 16 or buf[:5] != b'ANNO\0':
        raise figuren.Bad('no ANNO root')
    top = figuren.records(buf, 16, 16 + struct.unpack_from('<I', buf, 12)[0])
    anlagen = next((p for n, p in top if n == 'ANLAGEN'), None)
    if anlagen is None:
        raise figuren.Bad('no ANLAGEN')
    out = []
    for payload in figuren.entries_of(anlagen):
        if len(payload) < 8:
            raise figuren.Bad('ENTRY prefix')
        out.append({'id': struct.unpack_from('<I', payload, 4)[0],
                    'records': figuren.records(payload, 8, len(payload))})
    return out


def record_of(entry, name):
    return next((p for n, p in entry['records'] if n == name), b'')
