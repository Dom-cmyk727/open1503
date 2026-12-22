#!/usr/bin/env python3
"""Checks that a change to the computer players brings no undocumented constant.

Usage: python3 tools/ai/check_ai_constants.py [BASE]   (BASE: the branch merged into, default main)

Looks at what the change adds against BASE in the computer players' code (PATHS below) and fails on
- a number the change brings in: one the added lines hold more often than the removed lines
  (moved code brings none), 0 and 1 aside;
- a new named constant (constexpr kName) that the change adds.
Each hit is printed as path:line: reason. Exit code 1 when there are any.

A value is documented, and passes, when
- it is a named constant (constexpr kName = ...) with a /// comment directly above it, or above
  the group of constants it belongs to, that says what it follows from (or that it is tuning);
  the numbers on such a line pass as well;
- or it has an entry in tools/ai/ai_constants_allowlist.txt:
      VALUE | PATH (a glob) | derived from: WHAT IT FOLLOWS FROM
  An entry without its derivation is not taken.
The protocol for judging a tuning value is
"""
from __future__ import annotations

import collections
import fnmatch
import pathlib
import re
import subprocess
import sys

PATHS = ("src/sim/src/ai_*.cpp", "src/sim/src/ai_*.hpp")  # the engine and its modules
ALLOWLIST = "tools/ai/ai_constants_allowlist.txt"

NUMBER = re.compile(r"(?<![\w.])(0[xX][0-9a-fA-F']+|\d[\d']*(?:\.\d+)?(?:[eE][+-]?\d+)?)[uUlLfF]*(?![\w.])")
CONSTEXPR = re.compile(r"\bconstexpr\b[^=;(]*?\b(k[A-Z]\w*)\s*(?:=|\{)")
SMALL = ("0", "1", "0.0", "1.0")


def code_of(line: str) -> str:
    """The line without its comment and string literals."""
    line = re.sub(r'"(?:\\.|[^"\\])*"', '""', line)
    line = re.sub(r"'(?:\\.|[^'\\])'", "''", line)
    return line.split("//", 1)[0]


def number_value(text: str) -> str:
    t = text.replace("'", "")
    t = t.rstrip("uUlL") if t[:2].lower() == "0x" else t.rstrip("uUlLfF")
    try:
        return str(int(t, 0)) if not re.search(r"[.eE]", t) or t.lower().startswith("0x") else repr(float(t))
    except ValueError:
        return t


def diff(base: str) -> str:
    out = subprocess.run(["git", "diff", "-U0", "--no-color", f"{base}...HEAD", "--", *PATHS],
                         capture_output=True, text=True, check=True)
    return out.stdout


def changes(text: str) -> list[tuple[str, int, str, str, bool]]:
    """(path, line in the new file, '+' or '-', text, documented) for every changed code line.

    documented: an added constexpr line whose run of added lines above it (other constexpr lines
    and comments) holds a /// comment."""
    rows = []
    path = ""
    new_line = 0
    in_comment = False
    doc_run = False  # inside a run of added lines that started with a /// comment
    for raw in text.splitlines():
        if raw.startswith("+++ "):
            path = raw[6:] if raw.startswith("+++ b/") else ""
            continue
        if raw.startswith("--- ") or raw.startswith("diff "):
            continue
        if m := re.match(r"@@ -\d+(?:,\d+)? \+(\d+)", raw):
            new_line = int(m.group(1))
            in_comment = False
            doc_run = False
            continue
        if not raw or raw[0] not in "+-" or not path:
            continue
        sign, body = raw[0], raw[1:]
        stripped = body.strip()
        if sign == "+":
            if stripped.startswith("///"):
                doc_run = True
            elif not (stripped.startswith("//") or CONSTEXPR.search(code_of(body))):
                doc_run = False
        if in_comment or stripped.startswith("/*") or (in_comment and stripped.startswith("*")):
            in_comment = not stripped.endswith("*/")
            if sign == "+":
                new_line += 1
            continue
        documented = sign == "+" and doc_run and bool(CONSTEXPR.search(code_of(body)))
        rows.append((path, new_line, sign, body, documented))
        if sign == "+":
            new_line += 1
    return rows


def load_allowlist(root: pathlib.Path) -> list[tuple[str, str]]:
    entries = []
    path = root / ALLOWLIST
    if not path.is_file():
        return entries
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        parts = [p.strip() for p in line.split("|")]
        if len(parts) == 3 and parts[0] and parts[1] and re.match(r"derived from:\s*\S", parts[2]):
            entries.append((parts[0], parts[1]))
    return entries


def allowed(entries: list[tuple[str, str]], value: str, path: str) -> bool:
    return any((v == value or number_value(v) == value) and fnmatch.fnmatch(path, glob)
               for v, glob in entries)


def check(text: str, entries: list[tuple[str, str]]) -> list[str]:
    rows = changes(text)
    added: collections.Counter = collections.Counter()
    removed: collections.Counter = collections.Counter()
    names_removed = set()
    for path, _, sign, body, documented in rows:
        code = code_of(body)
        if documented:
            continue
        # A value listed for this file counts on neither side.
        values = [number_value(n) for n in NUMBER.findall(code) if not allowed(entries, n, path)]
        (added if sign == "+" else removed).update(v for v in values if v not in SMALL)
        if sign == "-":
            names_removed.update(m.group(1) for m in CONSTEXPR.finditer(code))
    budget = added - removed
    hits = []
    places: dict[str, list[str]] = collections.defaultdict(list)
    for path, line, sign, body, documented in rows:
        if sign != "+" or documented:
            continue
        code = code_of(body)
        for n in NUMBER.findall(code):
            v = number_value(n)
            if budget.get(v, 0) > 0 and not allowed(entries, n, path):
                places[v].append(f"{path}:{line}")
        for m in CONSTEXPR.finditer(code):
            name = m.group(1)
            if name not in names_removed and not allowed(entries, name, path):
                hits.append(f"{path}:{line}: new named constant {name} without a /// derivation")
    for v, where in sorted(places.items()):
        hits.append(f"{where[0]}: new number {v}: {budget[v]} more than before, "
                    f"added at {', '.join(where)}")
    return hits


def main(argv: list[str]) -> int:
    base = argv[1] if len(argv) > 1 else "main"
    root = pathlib.Path(subprocess.run(["git", "rev-parse", "--show-toplevel"], capture_output=True,
                                       text=True, check=True).stdout.strip())
    hits = check(diff(base), load_allowlist(root))
    for h in hits:
        print(h)
    if hits:
        print(f"{len(hits)} undocumented constant(s) in the computer players; name them with a "
              f"/// derivation or list them in {ALLOWLIST}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
