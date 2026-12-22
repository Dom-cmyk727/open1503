#!/usr/bin/env python3
"""town_audit.py: renders ASCII building-footprint zone maps of AI cities at checkpoint minutes.

Reads `<prefix>_tasks.tsv` and `<prefix>_minutes.tsv` emitted by `anno-sim-replay ai-playthrough`
and draws each AI capital's placed footprints by zone at minutes 15, 45, 90, and 180:
  K = Kontor / harbour       M = Market Hall         S = Market Stand
  P = Civic Service (Chapel, Tavern, School, Doctor, Fire Brigade, Courthouse, Pavilion)
  G = Grand Monument (Church, University, Bathhouse, Theatre, Library)
  H = House (4x4 block)      W = Workshop            F = Farm / Mine / Quarry
  D = Harbour / Land Defence . = Road
"""

from __future__ import annotations

import argparse
import csv
import pathlib
import sys

KONTOR_IDS = {1302, 1303, 1304}
MARKET_IDS = {1301, 1305, 1306}
STAND_IDS = {1310, 1313, 1314, 1315, 1316, 1317, 1318}
MONUMENT_IDS = {1325, 1376, 1377, 1379, 1381}
PUBLIC_IDS = {1320, 1335, 1336, 1339, 1346, 1350, 1355, 1386}
DEFENSE_IDS = {2220, 2221, 2223, 2229, 2230, 2233, 2246}

FOOTPRINTS = {
    501: (4, 4), 580: (4, 4),
    1301: (4, 4), 1302: (4, 4),
    1310: (1, 1), 1313: (1, 1), 1314: (1, 1), 1315: (1, 1), 1316: (1, 1), 1317: (1, 1), 1318: (1, 1),
    1320: (4, 3), 1335: (4, 3), 1346: (4, 4), 1350: (3, 3), 1355: (3, 3), 1339: (4, 4), 1386: (3, 3),
    1325: (6, 7), 1376: (7, 6), 1377: (5, 6), 1379: (8, 8), 1381: (5, 6),
    2220: (5, 5), 2230: (2, 2), 2246: (2, 2),
}


def classify(tid: int) -> tuple[str, tuple[int, int]]:
    if tid in KONTOR_IDS:
        return "K", FOOTPRINTS.get(tid, (4, 4))
    if tid in MARKET_IDS:
        return "M", FOOTPRINTS.get(tid, (4, 4))
    if tid in STAND_IDS:
        return "S", (1, 1)
    if tid in MONUMENT_IDS:
        return "G", FOOTPRINTS.get(tid, (6, 6))
    if tid in PUBLIC_IDS:
        return "P", FOOTPRINTS.get(tid, (4, 3))
    if tid in DEFENSE_IDS:
        return "D", FOOTPRINTS.get(tid, (2, 2))
    if tid in (501, 580) or 500 <= tid <= 599:
        return "H", (4, 4)
    if 1000 <= tid <= 1199:
        return "W", (3, 3)
    if (800 <= tid <= 899) or (1200 <= tid <= 1299):
        return "F", (3, 3)
    return "", (1, 1)


def render_city(prefix: pathlib.Path, player: int, checkpoints: list[int]) -> None:
    tasks_path = pathlib.Path(str(prefix) + "_tasks.tsv")
    mins_path = pathlib.Path(str(prefix) + "_minutes.tsv")
    events: list[tuple[int, str, int, int, int]] = []
    kontor_xy: tuple[int, int] | None = None
    with tasks_path.open(encoding="utf-8") as f:
        for row in csv.DictReader(f, delimiter="\t"):
            if int(row["player"]) != player:
                continue
            minute = int(row["tick"]) // 30000
            task = row["task"]
            tid = int(row["detail_id"]) if row["detail_id"].isdigit() else 0
            x, y = int(row["x"]), int(row["y"])
            if task == "found_capital" and kontor_xy is None:
                kontor_xy = (x, y)
                events.append((minute, "K", x, y, tid))
            elif task == "build":
                ch, _ = classify(tid)
                if ch:
                    events.append((minute, ch, x, y, tid))
            elif task == "build_road":
                events.append((minute, ".", x, y, tid))

    min_stats: dict[int, dict[str, str]] = {}
    if mins_path.exists():
        with mins_path.open(encoding="utf-8") as f:
            for row in csv.DictReader(f, delimiter="\t"):
                if int(row["player"]) == player:
                    min_stats[int(row["min"])] = row

    if kontor_xy is None:
        print(f"Player {player}: no capital founded.")
        return

    # Filter to primary island (within 65 tiles of capital Kontor).
    kx, ky = kontor_xy
    cap_events = [e for e in events if abs(e[2] - kx) <= 65 and abs(e[3] - ky) <= 65]

    for cp in checkpoints:
        sub = [e for e in cap_events if e[0] <= cp]
        pts = [(e[2], e[3]) for e in sub if e[1] != "."]
        if not pts:
            continue
        x0 = min(p[0] for p in pts) - 2
        y0 = min(p[1] for p in pts) - 2
        x1 = max(p[0] for p in pts) + 6
        y1 = max(p[1] for p in pts) + 6
        # Downsample 2x2 tiles -> 1 character cell for compact terminal view.
        w = max(1, (x1 - x0 + 1) // 2)
        h = max(1, (y1 - y0 + 1) // 2)
        grid = [[" " for _ in range(w)] for _ in range(h)]
        prio = {" ": 0, ".": 1, "F": 2, "W": 3, "H": 4, "D": 5, "P": 6, "S": 7, "M": 8, "G": 9, "K": 10}
        counts: dict[str, int] = {}
        house_d: list[int] = []
        farm_d: list[int] = []
        center_candidates = [(e[2], e[3]) for e in sub if e[1] in ("M", "P", "S")]
        cx = sum(p[0] for p in center_candidates) // len(center_candidates) if center_candidates else kx
        cy = sum(p[1] for p in center_candidates) // len(center_candidates) if center_candidates else ky
        for _, ch, bx, by, tid in sub:
            counts[ch] = counts.get(ch, 0) + 1
            _, (fw, fh) = classify(tid)
            if ch == "H":
                house_d.append(max(abs(bx + 2 - cx), abs(by + 2 - cy)))
            elif ch == "F":
                farm_d.append(max(abs(bx + 1 - cx), abs(by + 1 - cy)))
            for oy in range(fh):
                for ox in range(fw):
                    gx = (bx + ox - x0) // 2
                    gy = (by + oy - y0) // 2
                    if 0 <= gx < w and 0 <= gy < h and prio[ch] >= prio[grid[gy][gx]]:
                        grid[gy][gx] = ch
        st = min_stats.get(cp, {})
        pop = st.get("pop", "?")
        tiers = f"{st.get('h_pio','?')}/{st.get('h_set','?')}/{st.get('h_cit','?')}/{st.get('h_mer','?')}/{st.get('h_ari','?')}" if st else "?"
        h_med = sorted(house_d)[len(house_d) // 2] if house_d else 0
        f_med = sorted(farm_d)[len(farm_d) // 2] if farm_d else 0
        print(f"\n=== Player {player} @ m{cp:3d} | pop={pop} tiers={tiers} | "
              f"H={counts.get('H',0)} P={counts.get('P',0)} G={counts.get('G',0)} "
              f"S={counts.get('S',0)} M={counts.get('M',0)} W={counts.get('W',0)} F={counts.get('F',0)} "
              f"| med_dist(H={h_med}, F={f_med}) ===")
        for row in grid:
            line = "".join(row).rstrip()
            if line:
                print("  " + line)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("prefix", help="ai-playthrough output prefix (without _tasks.tsv)")
    ap.add_argument("--player", type=int, default=2, help="AI player slot (default: 2)")
    ap.add_argument("--minutes", default="15,45,90,180", help="comma-separated checkpoint minutes")
    args = ap.parse_args()
    cps = [int(x) for x in args.minutes.split(",") if x.strip()]
    render_city(pathlib.Path(args.prefix), args.player, cps)
    return 0


if __name__ == "__main__":
    sys.exit(main())
