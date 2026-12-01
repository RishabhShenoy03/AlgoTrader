#!/usr/bin/env python3
"""Experiment 9: month-end flow windows in ZN and ES (Etula et al. 2020; McConnell and Xu 2008),
with gold placebo and random-window controls. Pre-registered in
docs/research/2026-12-01/EDGE_SEARCH_PREREG_9_MONTH_END_FLOWS.md."""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import math
import random
import statistics
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from edge_search_trend_carry import SPECS, load_continuous, build_market  # noqa: E402

NOTIONAL = 100_000.0
STAGES = {"dev": (dt.date(2010, 7, 1), dt.date(2018, 12, 31)), "eval": (dt.date(2019, 1, 1), dt.date(2026, 6, 30))}
# arm: (market, direction, start offset from L, end offset from L); offsets index trading days
ARMS = {"E1_ZN_long_Lm8_to_Lm1": ("ZN", 1, -8, -1), "E2_ES_long_Lm1_to_Lp3": ("ES", 1, -1, 3)}
CONTROLS = {"E1inv_ZN_short_L_to_Lp3": ("ZN", -1, 0, 3), "E2pre_ES_long_Lm4_to_Lm1": ("ES", 1, -4, -1),
            "placebo_GC_Lm8_to_Lm1": ("GC", 1, -8, -1), "placebo_GC_Lm1_to_Lp3": ("GC", 1, -1, 3)}
TICKS = {"ZN": 15.625, "ES": 1.25, "GC": 1.00}
FEES = {"ZN": 2.51, "ES": 0.96, "GC": 0.96}
MULT = {"ZN": 1000, "ES": 5, "GC": 10}


def sha256(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def month_end_indices(dates):
    """Index of the last trading day of each month."""
    out = []
    for i in range(len(dates) - 1):
        if (dates[i].year, dates[i].month) != (dates[i + 1].year, dates[i + 1].month):
            out.append(i)
    return out


def event_pnl(mk, dates, idx_start, idx_end, direction, tick_mult):
    ret = mk["ret"]
    seg = [ret.get(d, None) for d in dates[idx_start + 1: idx_end + 1]]
    if any(r is None for r in seg) or not seg:
        return None
    gross = NOTIONAL * (math.exp(direction * sum(seg)) - 1.0)
    price = mk["price"].get(dates[idx_start], None)
    if price is None:
        return None
    return gross, price


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--continuous-csv", required=True)
    ap.add_argument("--map", required=True)
    ap.add_argument("--gc-daily-csv", required=True)
    ap.add_argument("--stage", choices=STAGES, required=True)
    ap.add_argument("--arms", default="E1_ZN_long_Lm8_to_Lm1,E2_ES_long_Lm1_to_Lp3")
    ap.add_argument("--seeds", type=int, default=500)
    ap.add_argument("--out", default="research/edge-search/runs")
    args = ap.parse_args()
    raw = load_continuous(args.continuous_csv, args.map, args.gc_daily_csv)
    markets = {r: build_market(r, p) for r, p in raw.items() if r in ("ZN", "ES", "GC") and 0 in p and 1 in p}
    lo, hi = STAGES[args.stage]
    stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out = Path(args.out) / f"month_end_{args.stage}_{stamp}"
    out.mkdir(parents=True, exist_ok=False)
    try:
        commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    except Exception:
        commit = "unknown"
    report = {"stage": args.stage, "arms": {}, "controls": {}}

    def run_arm(spec, tick_mult, rng=None):
        m, direction, a, b = spec
        mk = markets[m]
        dates = sorted(d for d in mk["ret"].index if lo <= d <= hi)
        full = sorted(mk["ret"].index)
        pos = {d: i for i, d in enumerate(full)}
        me = [pos[d] for d in dates if d in pos]
        me_idx = [i for i in month_end_indices(full) if full[i] in set(dates)]
        events = []
        for L in me_idx:
            if rng is not None:
                # random window of the same length inside the same calendar month
                month_days = [i for i in range(L - 25, L + 1) if i >= 0 and (full[i].year, full[i].month) == (full[L].year, full[L].month)]
                length = b - a
                if len(month_days) <= length:
                    continue
                s = rng.choice(month_days[: len(month_days) - length])
                i0, i1 = s, s + length
            else:
                i0, i1 = L + a, L + b
            if i0 < 0 or i1 >= len(full):
                continue
            r = event_pnl(mk, full, i0, i1, direction, tick_mult)
            if r is None:
                continue
            gross, price = r
            contracts = NOTIONAL / (price * MULT[m])
            cost = 2 * contracts * (FEES[m] + tick_mult * TICKS[m])
            events.append({"month_end": full[L], "entry": full[i0], "exit": full[i1], "gross": round(gross, 2), "cost": round(cost, 2), "net": round(gross - cost, 2),
                           "net_bps": round((gross - cost) / NOTIONAL * 1e4, 2)})
        return events

    def summarize(ev):
        nets = [e["net_bps"] for e in ev]
        n = len(nets)
        if n < 3:
            return {"n": n}
        mean, sd = statistics.fmean(nets), statistics.stdev(nets)
        top5 = sum(sorted(nets, reverse=True)[:5])
        return {"n": n, "mean_bps": round(mean, 2), "sd_bps": round(sd, 2), "t": round(mean / (sd / math.sqrt(n)), 2),
                "win_rate": round(sum(1 for x in nets if x > 0) / n, 3), "sum_bps": round(sum(nets), 1), "sum_without_top5_bps": round(sum(nets) - top5, 1),
                "by_year_bps": {y: round(sum(e["net_bps"] for e in ev if e["month_end"].year == y), 1) for y in sorted({e["month_end"].year for e in ev})}}

    arms = [a for a in args.arms.split(",") if a]
    for name in arms:
        spec = ARMS[name]
        res = {}
        for tm, label in ((1.0, "base"), (3.0, "stress")):
            ev = run_arm(spec, tm)
            res[label] = summarize(ev)
            if label == "base":
                with (out / f"{name}_events.csv").open("w") as fh:
                    fh.write("month_end,entry,exit,gross,cost,net,net_bps\n")
                    for e in ev:
                        fh.write(",".join(str(e[k]) for k in ("month_end", "entry", "exit", "gross", "cost", "net", "net_bps")) + "\n")
                rng = random.Random(20261201)
                totals = sorted(sum(e["net_bps"] for e in run_arm(spec, 1.0, rng)) for _ in range(args.seeds))
                actual = res["base"].get("sum_bps", 0.0)
                res["random_window_control"] = {"seeds": args.seeds, "p5": round(totals[int(0.05 * len(totals))], 1), "p50": round(totals[len(totals) // 2], 1),
                                                "p95": round(totals[int(0.95 * len(totals))], 1), "actual": actual,
                                                "percentile": round(sum(1 for x in totals if x < actual) / len(totals), 3)}
        report["arms"][name] = res
    for name, spec in CONTROLS.items():
        report["controls"][name] = summarize(run_arm(spec, 1.0))
    (out / "manifest.json").write_text(json.dumps({"continuous_csv": args.continuous_csv, "sha256": sha256(args.continuous_csv), "map": args.map,
                                                   "gc_daily_csv": args.gc_daily_csv, "commit": commit, "command": " ".join(sys.argv),
                                                   "generated_utc": stamp, "stage": [str(lo), str(hi)], "notional": NOTIONAL}, indent=2))
    (out / "summary.json").write_text(json.dumps(report, indent=2, default=str))
    for name, res in report["arms"].items():
        b = res["base"]
        print(f"{name}: n={b.get('n')} mean {b.get('mean_bps')} bps t={b.get('t')} win {b.get('win_rate')} sum {b.get('sum_bps')} w/o top5 {b.get('sum_without_top5_bps')} | stress mean {res['stress'].get('mean_bps')} | random ctrl {res['random_window_control']}")
        print("   by year:", b.get("by_year_bps"))
    for name, s in report["controls"].items():
        print(f"  control {name}: n={s.get('n')} mean {s.get('mean_bps')} bps t={s.get('t')}")
    print("written:", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
