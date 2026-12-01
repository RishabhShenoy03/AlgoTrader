#!/usr/bin/env python3
"""Experiment 11: ES/NQ overnight clock windows (Boyarchenko et al. 2023; Bondarenko & Muravyev
2023) on hourly front-month bars, with ZN placebo and random-hour control. Pre-registered in
docs/research/2026-12-01/EDGE_SEARCH_PREREG_11_ES_OVERNIGHT_WINDOWS.md."""
from __future__ import annotations

import argparse
import csv
import datetime as dt
import hashlib
import json
import math
import random
import statistics
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from edge_search import Grid, load_bars, fill, HM, TICK  # noqa: E402
import edge_search  # noqa: E402

STAGES = {"dev": (dt.date(2010, 7, 1), dt.date(2018, 12, 31)), "eval": (dt.date(2019, 1, 1), dt.date(2026, 6, 30))}
SPEC = {"ES": {"mult": 5.0, "tick": 0.25, "fee": 0.96}, "NQ": {"mult": 2.0, "tick": 0.25, "fee": 0.96}, "ZN": {"mult": 1000.0, "tick": 1 / 64, "fee": 2.51}}
COSTS = {"base": 1.0, "stress": 3.0}


def sha256(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def window(grid, sessions, days, start_mod, minutes, spec, ticks, cond=None, rng=None):
    out = []
    for i, d in enumerate(days):
        s = sessions[d]
        st = start_mod
        if rng is not None:
            starts = [m for m in grid.slots if grid.window(m, grid.bars(minutes)) is not None]
            st = rng.choice(starts)
        if cond is not None and not cond(i):
            continue
        slots = grid.window(st, grid.bars(minutes))
        if slots is None or any(x not in s for x in slots) or any(s[x].jump for x in slots[1:]):
            continue
        e_ref, x_ref = s[slots[0]].o, s[slots[-1]].o
        # fills: buy at open + ticks*tick, sell at open - ticks*tick, rounded to the instrument tick
        e = math.ceil((e_ref + ticks * spec["tick"]) / spec["tick"] - 1e-9) * spec["tick"]
        x = math.floor((x_ref - ticks * spec["tick"]) / spec["tick"] + 1e-9) * spec["tick"]
        gross = (x_ref - e_ref) * spec["mult"]
        net = (x - e) * spec["mult"] - 2 * spec["fee"]
        out.append({"td": d, "entry": s[slots[0]].ts, "exit": s[slots[-1]].ts, "gross": gross, "net": net, "bps": net / (e_ref * spec["mult"]) * 1e4})
    return out


def overnight_window(sessions, days, spec, ticks, rng=None):
    """Cross-session window: 16:00 open of day i to 09:00 open of day i+1 (N2)."""
    out = []
    for i in range(len(days) - 1):
        a, b = sessions[days[i]], sessions[days[i + 1]]
        st = HM(16)
        if rng is not None:
            st = rng.choice([HM(h) for h in (9, 10, 11, 12, 13, 14, 15, 16)])
        if st not in a or HM(9) not in b or (days[i + 1] - days[i]).days > 4:
            continue
        e_ref, x_ref = a[st].o, b[HM(9)].o
        if abs(x_ref / e_ref - 1) > 0.08:
            continue  # roll or data glitch guard
        e = math.ceil((e_ref + ticks * spec["tick"]) / spec["tick"] - 1e-9) * spec["tick"]
        x = math.floor((x_ref - ticks * spec["tick"]) / spec["tick"] + 1e-9) * spec["tick"]
        gross = (x_ref - e_ref) * spec["mult"]
        net = (x - e) * spec["mult"] - 2 * spec["fee"]
        out.append({"td": days[i + 1], "entry": a[st].ts, "exit": b[HM(9)].ts, "gross": gross, "net": net, "bps": net / (e_ref * spec["mult"]) * 1e4})
    return out


def summarize(tr):
    nets = [t["net"] for t in tr]
    n = len(nets)
    if n < 3:
        return {"n": n}
    m, sd = statistics.fmean(nets), statistics.stdev(nets)
    g = [t["gross"] for t in tr]
    gm, gsd = statistics.fmean(g), statistics.stdev(g)
    bps = statistics.fmean(t["bps"] for t in tr)
    top5 = sum(sorted(nets, reverse=True)[:5])
    return {"n": n, "sum_net": round(sum(nets), 2), "mean_net": round(m, 3), "mean_bps": round(bps, 3), "t": round(m / (sd / math.sqrt(n)), 2),
            "mean_gross": round(gm, 3), "t_gross": round(gm / (gsd / math.sqrt(n)), 2),
            "win_rate": round(sum(1 for x in nets if x > 0) / n, 3), "net_without_top5": round(sum(nets) - top5, 2),
            "by_year": {y: round(sum(t["net"] for t in tr if t["td"].year == y), 2) for y in sorted({t["td"].year for t in tr})}}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--es", required=True)
    ap.add_argument("--nq", required=True)
    ap.add_argument("--zn", required=True)
    ap.add_argument("--stage", choices=STAGES, required=True)
    ap.add_argument("--arms", default="N1,N1c,N2,N3")
    ap.add_argument("--seeds", type=int, default=500)
    ap.add_argument("--out", default="research/edge-search/runs")
    args = ap.parse_args()
    grid = Grid(60)
    lo, hi = STAGES[args.stage]
    data = {}
    for k, p in (("ES", args.es), ("NQ", args.nq), ("ZN", args.zn)):
        sess, dropped = load_bars(Path(p), 0.5, 60, set(grid.slots))
        data[k] = ({d: s for d, s in sess.items() if lo <= d <= hi}, dropped)
    stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out = Path(args.out) / f"overnight_windows_{args.stage}_{stamp}"
    out.mkdir(parents=True, exist_ok=False)
    try:
        commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    except Exception:
        commit = "unknown"
    report = {"stage": args.stage, "dropped": {k: v[1] for k, v in data.items()}, "arms": {}, "controls": {}}
    arms = args.arms.split(",")

    def prior_cash_negative(sessions, days):
        flags = {}
        for i, d in enumerate(days):
            if i == 0:
                flags[i] = False
                continue
            p = sessions[days[i - 1]]
            flags[i] = (HM(9) in p and HM(16) in p and p[HM(16)].o < p[HM(9)].o)
        return lambda i: flags.get(i, False)

    defs = {"N1": ("ES", HM(2), 60, None), "N2": ("ES", HM(16), 17 * 60, None), "N3": ("NQ", HM(2), 60, None)}
    for name in arms:
        if name == "N1c":
            sessions, _ = data["ES"]
            days = sorted(sessions)
            cond = prior_cash_negative(sessions, days)
            mk, st, mins = "ES", HM(2), 60
        else:
            mk, st, mins, cond = defs[name]
            sessions, _ = data[mk]
            days = sorted(sessions)
        res = {}
        runner = (lambda sess, dd, spec, ticks, rng=None: overnight_window(sess, dd, spec, ticks, rng=rng)) if name == "N2" else \
                 (lambda sess, dd, spec, ticks, rng=None: window(grid, sess, dd, st, mins, spec, ticks, cond=cond, rng=rng))
        for cname, ticks in COSTS.items():
            tr = runner(sessions, days, SPEC[mk], ticks)
            res[cname] = summarize(tr)
            if cname == "base":
                with (out / f"{name}_trades.csv").open("w", newline="") as fh:
                    w = csv.writer(fh)
                    w.writerow(["td", "entry", "exit", "gross", "net", "bps"])
                    w.writerows([(t["td"], t["entry"], t["exit"], round(t["gross"], 2), round(t["net"], 2), round(t["bps"], 3)) for t in tr])
                rng = random.Random(20261201)
                totals = sorted(sum(t["net"] for t in runner(sessions, days, SPEC[mk], 1.0, rng=rng)) for _ in range(args.seeds))
                actual = res["base"].get("sum_net", 0.0)
                res["random_hour_control"] = {"seeds": args.seeds, "p5": round(totals[int(0.05 * len(totals))], 2), "p50": round(totals[len(totals) // 2], 2),
                                              "p95": round(totals[int(0.95 * len(totals))], 2), "actual": actual, "percentile": round(sum(1 for x in totals if x < actual) / len(totals), 3)}
        # placebo on ZN with the same window (judged on gross t, since ZN's tick cost dominates its hourly P&L)
        zs, _ = data["ZN"]
        res["placebo_ZN"] = summarize(runner(zs, sorted(zs), SPEC["ZN"], 1.0))
        report["arms"][name] = res
    # ES hour-of-day table and cash-hours control (dev only)
    sessions, _ = data["ES"]
    days = sorted(sessions)
    if args.stage == "dev":
        table = []
        for s in grid.slots[:-1]:
            tr = window(grid, sessions, days, s, 60, SPEC["ES"], 0.0)
            if len(tr) > 10:
                g = [t["gross"] for t in tr]
                table.append({"slot_et": f"{s // 60:02d}:{s % 60:02d}", "n": len(g), "mean_gross_usd": round(statistics.fmean(g), 2), "t": round(statistics.fmean(g) / (statistics.stdev(g) / math.sqrt(len(g))), 2)})
        report["controls"]["ES_hour_of_day_gross"] = table
        report["controls"]["bonferroni_t_threshold_23"] = 2.99
    report["controls"]["ES_cash_hours_0900_1600_long"] = summarize(window(grid, sessions, days, HM(9), 7 * 60, SPEC["ES"], 1.0))
    (out / "manifest.json").write_text(json.dumps({"es": args.es, "es_sha256": sha256(args.es), "nq_sha256": sha256(args.nq), "zn_sha256": sha256(args.zn),
                                                   "commit": commit, "command": " ".join(sys.argv), "generated_utc": stamp, "stage": [str(lo), str(hi)], "spec": SPEC}, indent=2))
    (out / "summary.json").write_text(json.dumps(report, indent=2, default=str))
    for name, r in report["arms"].items():
        b = r["base"]
        print(f"{name}: n={b.get('n')} mean ${b.get('mean_net')} ({b.get('mean_bps')} bps) t={b.get('t')} win {b.get('win_rate')} sum {b.get('sum_net')} w/o top5 {b.get('net_without_top5')} | stress mean {r['stress'].get('mean_net')} | random {r['random_hour_control']} | ZN placebo mean {r['placebo_ZN'].get('mean_net')} t {r['placebo_ZN'].get('t')}")
        print("   by year:", b.get("by_year"))
    if "ES_hour_of_day_gross" in report["controls"]:
        print("ES hour-of-day (dev, gross, t):", [(x["slot_et"], x["t"]) for x in report["controls"]["ES_hour_of_day_gross"]])
    print("cash hours control:", {k: report["controls"]["ES_cash_hours_0900_1600_long"].get(k) for k in ("n", "mean_net", "t")})
    print("written:", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
