#!/usr/bin/env python3
"""measure.py: runs computer-player games headless and compares two builds.

The protocol is (with Review §6.10 hardening):
  - Saves run metadata (`ai_mode`, `ai_subsidy`, `step_ms`, `minutes`, `island_size`, `plan`)
    and refuses mismatched baseline/candidate verdicts unless `--allow-mismatch` is given.
  - Separates survival metrics (`bankrupt_rate`, `first_bankrupt_min`, `never_established_rate`,
    `solvent_rate`, `collapse`), properly censors `merchant_minute` (None when unreached, plus
    `merchant_reached_rate`), emits None for zero-house ratios, preserves per-seat/worst records,
    uses paired seed-level deltas (distinguishing `inconclusive` vs `same`), and reports
    independent survival / legality / progress / perf gates.

  run      --bin anno-sim-replay --tag NAME --out DIR [--plan plan.json] [--jobs N]
           [--ai-mode original|improved] [--no-ai-subsidy] [--step-ms 20]
           [--island-size medium] [--minutes 240]
  collect  --out DIR --tag NAME
  verdict  A.json B.json [--allow-mismatch]
"""

from __future__ import annotations

import argparse
import concurrent.futures
import csv
import json
import math
import os
import pathlib
import statistics
import subprocess
import sys

DEFAULT_PLAN = {
    "minutes": 240,
    "phases": [0, 1, 2, 3],
    "maps": [
        {"seed": 7, "players": 4, "map_size": "medium", "no_human": False},
        {"seed": 11, "players": 6, "map_size": "large", "no_human": True},
        {"seed": 23, "players": 8, "map_size": "huge", "no_human": True},
    ],
}

AI_KINDS = {"12", "13"}
COLLAPSE_SHARE = 0.70  # a player ends below 70 % of its positive peak
ESTABLISHED_PEAK = 50  # below 50 peak pop counts as never established
METRICS = [
    "bankrupt_rate",
    "solvent_rate",
    "collapse",
    "never_established_rate",
    "pop_final",
    "pop_peak",
    "money_final",
    "debt_minutes",
    "cities_final",
    "upper_houses",
    "merchant_reached_rate",
    "settler_share",
    "citizen_share",
    "ai_rejects",
]
CENSORED_METRICS = ["first_bankrupt_min", "merchant_minute"]
EXTRA_METRICS = [
    "bph_m30",
    "bph_final",
    "houses_per_stand_kind",
    "roads_per_house",
    "net_gold_pm",
    "ai_pass_avg_ms",
    "ai_pass_p95_ms",
    "ai_pass_p99_ms",
    "ai_pass_max_ms",
    "ai_cpu_ms_per_sim_min",
]
HIGHER_IS_BETTER = {
    "solvent_rate",
    "pop_final",
    "pop_peak",
    "money_final",
    "cities_final",
    "upper_houses",
    "merchant_reached_rate",
    "settler_share",
    "citizen_share",
    "houses_per_stand_kind",
    "net_gold_pm",
    "first_bankrupt_min",
}
HOUSE_STAGES = ["h_pio", "h_set", "h_cit", "h_mer", "h_ari"]
META_KEYS = ("ai_mode", "ai_subsidy", "step_ms", "minutes", "island_size")


def share_from(row: dict, stage: int) -> float | None:
    """Share of houses in `row` at `stage` (0 pioneers .. 4 aristocrats) or better; None if 0."""
    counts = [int(row[k]) for k in HOUSE_STAGES]
    total = sum(counts)
    return sum(counts[stage:]) / total if total > 0 else None


def mean_or_none(vals: list[float | None]) -> float | None:
    clean = [v for v in vals if v is not None]
    return statistics.fmean(clean) if clean else None


def run_name(m: dict, phase: int) -> str:
    human = "nohuman" if m.get("no_human") else "human"
    return f"s{m['seed']}-p{m['players']}-{m['map_size']}-{human}-ph{phase}"


def run_one(
    binary: str,
    out: pathlib.Path,
    tag: str,
    minutes: int,
    m: dict,
    phase: int,
    ai_mode: str = "original",
    ai_subsidy: bool = True,
    step_ms: int = 20,
    island_size: str | None = None,
) -> str:
    name = run_name(m, phase)
    prefix = out / tag / name
    prefix.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        binary,
        "ai-playthrough",
        "--minutes",
        str(minutes),
        "--seed",
        str(m["seed"]),
        "--players",
        str(m["players"]),
        "--map-size",
        m["map_size"],
        "--phase",
        str(phase),
        "--step-ms",
        str(step_ms),
        "--out-prefix",
        str(prefix),
    ]
    if island_size:
        cmd += ["--island-size", island_size]
    if m.get("no_human"):
        cmd.append("--no-human")
    if ai_mode != "original":
        cmd += ["--ai-mode", ai_mode]
        if not ai_subsidy:
            cmd.append("--no-ai-subsidy")
    with open(str(prefix) + ".log", "w", encoding="utf-8") as log:
        rc = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, check=False).returncode
    return f"{name} rc={rc}"


def cmd_run(args: argparse.Namespace) -> int:
    if not os.environ.get("ANNO1503_GAME_DIR"):
        print("measure: ANNO1503_GAME_DIR is not set", file=sys.stderr)
        return 2
    plan = dict(DEFAULT_PLAN)
    if args.plan:
        plan = json.loads(pathlib.Path(args.plan).read_text(encoding="utf-8"))
    minutes = args.minutes if args.minutes is not None else int(plan["minutes"])
    out = pathlib.Path(args.out)
    tag_dir = out / args.tag
    tag_dir.mkdir(parents=True, exist_ok=True)
    meta = {
        "ai_mode": args.ai_mode,
        "ai_subsidy": not args.no_ai_subsidy,
        "step_ms": args.step_ms,
        "minutes": minutes,
        "island_size": args.island_size or "default",
        "plan": {"minutes": minutes, "phases": plan["phases"], "maps": plan["maps"]},
    }
    (tag_dir / "_meta.json").write_text(json.dumps(meta, indent=2), encoding="utf-8")
    jobs = [(m, ph) for m in plan["maps"] for ph in plan["phases"]]
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futures = [
            pool.submit(
                run_one,
                args.bin,
                out,
                args.tag,
                minutes,
                m,
                ph,
                args.ai_mode,
                not args.no_ai_subsidy,
                args.step_ms,
                args.island_size,
            )
            for m, ph in jobs
        ]
        for f in concurrent.futures.as_completed(futures):
            print(f.result(), flush=True)
    return 0


def metrics_of(prefix: pathlib.Path) -> dict | None:
    minutes = pathlib.Path(str(prefix) + "_minutes.tsv")
    rejects = pathlib.Path(str(prefix) + "_rejects.tsv")
    log_file = pathlib.Path(str(prefix) + ".log")
    if not minutes.exists():
        return None
    series: dict[str, list[dict]] = {}
    player_kind: dict[str, str] = {}
    with minutes.open(encoding="utf-8") as f:
        for row in csv.DictReader(f, delimiter="\t"):
            player_kind[row["player"]] = row["kind"]
            if row["kind"] in AI_KINDS:
                series.setdefault(row["player"], []).append(row)
    if not series:
        return None
    per_player: list[dict] = []
    blockers: dict[str, int] = {}
    for pid, rows in sorted(series.items(), key=lambda kv: int(kv[0])):
        pops = [int(r["pop"]) for r in rows]
        last = rows[-1]
        peak = max(pops)
        houses_end = sum(int(last[k]) for k in HOUSE_STAGES)
        blds_end = int(last["blds"])
        non_house_end = max(0, blds_end - houses_end)
        m30 = next((r for r in rows if int(r["min"]) == 30), last)
        h30 = sum(int(m30[k]) for k in HOUSE_STAGES)
        bph30 = max(0, int(m30["blds"]) - h30) / h30 if h30 > 0 else None
        bph_end = non_house_end / houses_end if houses_end > 0 else None
        stands_end = int(last["stands"])
        stand_kinds = int(last.get("stand_kinds") or 0)
        h_per_stand_kind = (
            (houses_end * stand_kinds / stands_end)
            if (houses_end > 0 and stands_end > 0 and stand_kinds > 0)
            else None
        )
        first_bkr = next((int(r["min"]) for r in rows if r.get("state") == "2"), None)
        bankrupt = 1.0 if (first_bkr is not None or last.get("state") == "2") else 0.0
        solvent = 1.0 if (int(last["money"]) >= 0 and bankrupt == 0.0) else 0.0
        merch_min = next(
            (int(r["min"]) for r in rows if int(r["h_mer"]) + int(r["h_ari"]) > 0), None
        )
        for r in rows:
            if int(r["min"]) >= 10:
                bl = r.get("ascent_blocker", "")
                if bl and bl != "none":
                    blockers[bl] = blockers.get(bl, 0) + 1
        per_player.append(
            {
                "player": int(pid),
                "bankrupt_rate": bankrupt,
                "first_bankrupt_min": first_bkr,
                "never_established_rate": 1.0 if peak < ESTABLISHED_PEAK else 0.0,
                "solvent_rate": solvent,
                "pop_final": pops[-1],
                "pop_peak": peak,
                "collapse": 1.0 if peak > 0 and pops[-1] < COLLAPSE_SHARE * peak else 0.0,
                "money_final": int(last["money"]),
                "debt_minutes": sum(1 for r in rows if int(r["money"]) < 0),
                "cities_final": int(last["cities"]),
                "upper_houses": int(last["h_mer"]) + int(last["h_ari"]),
                "merchant_reached_rate": 1.0 if merch_min is not None else 0.0,
                "merchant_minute": merch_min,
                "settler_share": share_from(last, 1),
                "citizen_share": share_from(last, 2),
                "bph_m30": bph30,
                "bph_final": bph_end,
                "houses_per_stand_kind": h_per_stand_kind,
                "roads_per_house": (int(last["roads"]) / houses_end) if houses_end > 0 else None,
                "net_gold_pm": int(last.get("income_pm") or 0) - int(last.get("upkeep_pm") or 0),
                "end_blocker": last.get("ascent_blocker", "none"),
            }
        )
    out: dict = {}
    for k in METRICS + CENSORED_METRICS + [
        "bph_m30",
        "bph_final",
        "houses_per_stand_kind",
        "roads_per_house",
        "net_gold_pm",
    ]:
        if k == "ai_rejects":
            continue
        out[k] = mean_or_none([p[k] for p in per_player])
    out["rivals_n"] = len(per_player)
    out["bankrupt_k"] = sum(1 for p in per_player if p["bankrupt_rate"] > 0.0)
    out["merchant_k"] = sum(1 for p in per_player if p["merchant_reached_rate"] > 0.0)
    out["worst_money_final"] = min(p["money_final"] for p in per_player)
    out["worst_pop_final"] = min(p["pop_final"] for p in per_player)
    out["seats"] = [
        {
            "player": p["player"],
            "pop_final": p["pop_final"],
            "pop_peak": p["pop_peak"],
            "money_final": p["money_final"],
            "first_bankrupt_min": p["first_bankrupt_min"],
            "merchant_minute": p["merchant_minute"],
            "end_blocker": p["end_blocker"],
        }
        for p in per_player
    ]
    rival_rejects = 0
    pirate_rejects = 0
    if rejects.exists():
        with rejects.open(encoding="utf-8") as f:
            for row in csv.DictReader(f, delimiter="\t"):
                if row.get("by_ai") == "1":
                    kind = player_kind.get(row.get("player", ""), "")
                    if kind in AI_KINDS:
                        rival_rejects += 1
                    elif kind == "15":
                        pirate_rejects += 1
    out["ai_rejects"] = rival_rejects / len(per_player)
    out["pirate_rejects"] = pirate_rejects
    out["blockers"] = dict(sorted(blockers.items(), key=lambda kv: -kv[1])[:8])
    if log_file.exists():
        txt = log_file.read_text(encoding="utf-8", errors="ignore")
        for tok in txt.split():
            for key in (
                "ai_pass_avg_ms",
                "ai_pass_p50_ms",
                "ai_pass_p95_ms",
                "ai_pass_p99_ms",
                "ai_pass_max_ms",
                "ai_cpu_ms_per_sim_min",
            ):
                if tok.startswith(key + "="):
                    out[key] = float(tok.split("=", 1)[1])
    return out


def cmd_collect(args: argparse.Namespace) -> int:
    base = pathlib.Path(args.out) / args.tag
    meta_path = base / "_meta.json"
    meta = json.loads(meta_path.read_text(encoding="utf-8")) if meta_path.exists() else {}
    rows = []
    for minutes in sorted(base.glob("*_minutes.tsv")):
        prefix = pathlib.Path(str(minutes)[: -len("_minutes.tsv")])
        m = metrics_of(prefix)
        if m is not None:
            m["run"] = prefix.name
            rows.append(m)
    target = pathlib.Path(args.out) / f"{args.tag}.json"
    payload = {"meta": meta, "runs": rows}
    target.write_text(json.dumps(payload, indent=1), encoding="utf-8")
    print(f"{len(rows)} runs -> {target}")
    return 0 if rows else 1


def load_bundle(path: str) -> tuple[dict, list[dict]]:
    raw = json.loads(pathlib.Path(path).read_text(encoding="utf-8"))
    if isinstance(raw, list):
        return {}, raw
    return raw.get("meta", {}), raw.get("runs", [])


def mean_se(values: list[float]) -> tuple[float, float]:
    mean = statistics.fmean(values)
    if len(values) < 2:
        return mean, math.inf
    return mean, statistics.stdev(values) / math.sqrt(len(values))


def compare_metric(
    k: str, a_rows: list[dict], b_rows: list[dict], paired: bool
) -> tuple[float | None, float | None, float | None, float, str]:
    if paired:
        by_a = {r["run"]: r.get(k) for r in a_rows}
        by_b = {r["run"]: r.get(k) for r in b_rows}
        common = [name for name in by_a if name in by_b and by_a[name] is not None and by_b[name] is not None]
        if not common:
            return None, None, None, math.inf, "inconclusive"
        va = [float(by_a[n]) for n in common]
        vb = [float(by_b[n]) for n in common]
        ma = statistics.fmean(va)
        mb = statistics.fmean(vb)
        deltas = [y - x for x, y in zip(va, vb)]
        diff, se = mean_se(deltas)
        two_se = 2.0 * se
    else:
        va = [float(r[k]) for r in a_rows if r.get(k) is not None]
        vb = [float(r[k]) for r in b_rows if r.get(k) is not None]
        if not va or not vb:
            return None, None, None, math.inf, "inconclusive"
        ma, sa = mean_se(va)
        mb, sb = mean_se(vb)
        diff = mb - ma
        two_se = 2.0 * math.sqrt(sa * sa + sb * sb)
    if math.isinf(two_se) or len(va) < 2 or len(vb) < 2:
        return ma, mb, diff, two_se, "inconclusive"
    if abs(diff) <= two_se:
        return ma, mb, diff, two_se, "same"
    if (diff > 0) == (k in HIGHER_IS_BETTER):
        return ma, mb, diff, two_se, "better"
    return ma, mb, diff, two_se, "worse"


def fmt_num(v: float | None, prec: int = 2) -> str:
    if v is None or math.isinf(v) or math.isnan(v):
        return "n/a".rjust(10)
    return f"{v:10.{prec}f}"


def cmd_verdict(args: argparse.Namespace) -> int:
    meta_a, a = load_bundle(args.a)
    meta_b, b = load_bundle(args.b)
    mismatches = [
        f"{k}: A={meta_a.get(k)} vs B={meta_b.get(k)}"
        for k in META_KEYS
        if (meta_a or meta_b) and meta_a.get(k) != meta_b.get(k)
    ]
    if mismatches and not args.allow_mismatch:
        print("verdict: REFUSED due to mismatched run metadata:", file=sys.stderr)
        for m in mismatches:
            print(f"  {m}", file=sys.stderr)
        print("Re-run under identical settings or pass --allow-mismatch.", file=sys.stderr)
        return 2
    a_names = {r.get("run") for r in a}
    b_names = {r.get("run") for r in b}
    paired = bool(a_names and a_names == b_names and None not in a_names)
    print(f"A {args.a}: {len(a)} runs, B {args.b}: {len(b)} runs ({'paired' if paired else 'unpaired'})")
    print(f"{'metric':24} {'A':>10} {'B':>10} {'B-A':>10} {'2 SE':>10}  verdict")
    worse = 0
    verdicts: dict[str, str] = {}
    for k in METRICS:
        ma, mb, diff, two_se, v = compare_metric(k, a, b, paired)
        verdicts[k] = v
        if v == "worse":
            worse += 1
        print(f"{k:24} {fmt_num(ma)} {fmt_num(mb)} {fmt_num(diff)} {fmt_num(two_se)}  {v}")
    print("--- censored event times (only over seats reaching the event) ---")
    for k in CENSORED_METRICS:
        ma, mb, diff, two_se, v = compare_metric(k, a, b, paired)
        ka = sum(r.get("bankrupt_k" if k == "first_bankrupt_min" else "merchant_k", 0) for r in a)
        na = sum(r.get("rivals_n", 0) for r in a)
        kb = sum(r.get("bankrupt_k" if k == "first_bankrupt_min" else "merchant_k", 0) for r in b)
        nb = sum(r.get("rivals_n", 0) for r in b)
        print(
            f"{k:24} {fmt_num(ma)} {fmt_num(mb)} {fmt_num(diff)} {fmt_num(two_se)}  {v} "
            f"(A={ka}/{na}, B={kb}/{nb})"
        )
    extras = [
        k for k in EXTRA_METRICS if any(r.get(k) is not None for r in a) and any(r.get(k) is not None for r in b)
    ]
    if extras:
        print("--- extended / performance metrics ---")
        for k in extras:
            ma, mb, diff, two_se, v = compare_metric(k, a, b, paired)
            verdicts[k] = v
            print(f"{k:24} {fmt_num(ma, 3)} {fmt_num(mb, 3)} {fmt_num(diff, 3)} {fmt_num(two_se, 3)}  {v}")
    # Separate §6.10 release gates: survival, legality, progress, perf.
    gates = {
        "survival": all(verdicts.get(k) != "worse" for k in ("bankrupt_rate", "solvent_rate", "collapse")),
        "legality": verdicts.get("ai_rejects") != "worse" and sum(r.get("ai_rejects", 0) for r in b) == 0,
        "progress": all(verdicts.get(k) != "worse" for k in ("pop_final", "upper_houses", "merchant_reached_rate")),
        "perf": all(verdicts.get(k) != "worse" for k in ("ai_pass_p95_ms", "ai_pass_max_ms")),
    }
    print("gates:", " ".join(f"{g}={'PASS' if ok else 'FAIL'}" for g, ok in gates.items()))
    return 1 if worse or not all(gates.values()) else 0


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run")
    r.add_argument("--bin", required=True)
    r.add_argument("--tag", required=True)
    r.add_argument("--out", required=True)
    r.add_argument("--plan")
    r.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 2))
    r.add_argument("--ai-mode", choices=["original", "improved"], default="original")
    r.add_argument("--no-ai-subsidy", action="store_true")
    r.add_argument("--step-ms", type=int, default=20)
    r.add_argument("--island-size", choices=["small", "medium", "large", "huge"])
    r.add_argument("--minutes", type=int)
    c = sub.add_parser("collect")
    c.add_argument("--out", required=True)
    c.add_argument("--tag", required=True)
    v = sub.add_parser("verdict")
    v.add_argument("a")
    v.add_argument("b")
    v.add_argument("--allow-mismatch", action="store_true")
    args = p.parse_args()
    return {"run": cmd_run, "collect": cmd_collect, "verdict": cmd_verdict}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
