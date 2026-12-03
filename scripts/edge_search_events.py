#!/usr/bin/env python3
"""Experiment 13: Treasury auction price pressure (ZN), pre-refunding gains (ZN) and FOMC windows (ES)
on hourly front-month bars, with non-event baselines, random-day controls and an ES placebo.
Pre-registered in docs/research/2026-12-03/EDGE_SEARCH_PREREG_13_TREASURY_EVENTS.md."""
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
from edge_search import Grid, load_bars, HM  # noqa: E402

STAGES = {"dev": (dt.date(2010, 7, 1), dt.date(2018, 12, 31)), "eval": (dt.date(2019, 1, 1), dt.date(2026, 6, 30))}
SPEC = {"ZN": {"mult": 1000.0, "tick": 1 / 64, "fee": 2.51}, "ES": {"mult": 5.0, "tick": 0.25, "fee": 0.96}}  # ES via MES economics
COSTS = {"base": 1.0, "stress": 3.0}
COUPON_TERMS = {"2-Year", "3-Year", "5-Year", "7-Year", "10-Year", "20-Year", "30-Year"}


def sha256(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def first_wednesdays(years, months=(2, 5, 8, 11)):
    out = set()
    for y in years:
        for m in months:
            d = dt.date(y, m, 1)
            while d.weekday() != 2:
                d += dt.timedelta(days=1)
            out.add(d)
    return out


def trade(sessions, days, d, start, end_, direction, spec, ticks, next_day=False):
    """Open at `start` on day d, close at `end_` on d (or on the next trade date if next_day)."""
    s = sessions.get(d)
    if s is None or start not in s:
        return None
    if next_day:
        i = days.index(d)
        if i + 1 >= len(days):
            return None
        s2 = sessions[days[i + 1]]
    else:
        s2 = s
    if end_ not in s2:
        return None
    e_ref, x_ref = s[start].o, s2[end_].o
    if abs(x_ref / e_ref - 1) > 0.08:
        return None
    e = e_ref + direction * ticks * spec["tick"]
    x = x_ref - direction * ticks * spec["tick"]
    gross = direction * (x_ref - e_ref) * spec["mult"]
    net = direction * (x - e) * spec["mult"] - 2 * spec["fee"]
    return {"date": d, "gross": round(gross, 2), "net": round(net, 2), "bps": round(net / (e_ref * spec["mult"]) * 1e4, 3)}


def summarize(tr):
    nets = [t["net"] for t in tr]
    n = len(nets)
    if n < 3:
        return {"n": n}
    m, sd = statistics.fmean(nets), statistics.stdev(nets)
    g = [t["gross"] for t in tr]
    top5 = sum(sorted(nets, reverse=True)[:5])
    return {"n": n, "sum_net": round(sum(nets), 2), "mean_net": round(m, 2), "sd": round(sd, 2), "t": round(m / (sd / math.sqrt(n)), 2),
            "mean_gross": round(statistics.fmean(g), 2), "mean_bps": round(statistics.fmean(t["bps"] for t in tr), 2),
            "win_rate": round(sum(1 for x in nets if x > 0) / n, 3), "net_without_top5": round(sum(nets) - top5, 2),
            "by_year": {y: round(sum(t["net"] for t in tr if t["date"].year == y), 2) for y in sorted({t["date"].year for t in tr})}}


def diff_t(a, b):
    """Welch t for mean(a) - mean(b)."""
    if len(a) < 3 or len(b) < 3:
        return None
    ma, mb = statistics.fmean(a), statistics.fmean(b)
    va, vb = statistics.variance(a), statistics.variance(b)
    se = math.sqrt(va / len(a) + vb / len(b))
    return round((ma - mb) / se, 2) if se > 0 else None


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--zn", required=True)
    ap.add_argument("--es", required=True)
    ap.add_argument("--auctions", required=True)
    ap.add_argument("--fomc", required=True)
    ap.add_argument("--stage", choices=STAGES, required=True)
    ap.add_argument("--arms", default="T1,T2,T3,R1,F1,F2")
    ap.add_argument("--seeds", type=int, default=500)
    ap.add_argument("--out", default="research/edge-search/runs")
    args = ap.parse_args()
    grid = Grid(60)
    lo, hi = STAGES[args.stage]
    zn, dz = load_bars(Path(args.zn), 0.5, 60, set(grid.slots))
    es, de = load_bars(Path(args.es), 0.5, 60, set(grid.slots))
    zn = {d: s for d, s in zn.items() if lo - dt.timedelta(days=3) <= d <= hi}
    es = {d: s for d, s in es.items() if lo - dt.timedelta(days=3) <= d <= hi}
    zdays, edays = sorted(zn), sorted(es)
    auctions = {}
    with open(args.auctions) as fh:
        for r in csv.DictReader(fh):
            # tenor_years maps reopening terms such as "9-Year 10-Month" onto the 10-year auction
            tenor = r.get("tenor_years") or ""
            if tenor.isdigit() and int(tenor) in (2, 3, 5, 7, 10, 20, 30) and r["auction_date"]:
                auctions.setdefault(dt.date.fromisoformat(r["auction_date"]), set()).add(int(tenor))
    ten = {d for d, tenors in auctions.items() if 10 in tenors}
    allc = set(auctions)
    fomc = {dt.date.fromisoformat(r["decision_date"]) for r in csv.DictReader(open(args.fomc))}
    refund = first_wednesdays(range(lo.year, hi.year + 1))
    stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out = Path(args.out) / f"events_{args.stage}_{stamp}"
    out.mkdir(parents=True, exist_ok=False)
    try:
        commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    except Exception:
        commit = "unknown"

    def prev_trade_day(days, d):
        i = days.index(d) if d in days else None
        if i is None:
            cands = [x for x in days if x < d]
            return cands[-1] if cands else None
        return days[i - 1] if i > 0 else None

    # arm definitions: (market, event set resolver -> list of (day, start, end, direction, next_day))
    def ev_T1(days):
        return [(d, HM(9), HM(13), -1, False) for d in days if d in ten and lo <= d <= hi]

    def ev_T2(days):
        return [(d, HM(13), HM(16), 1, False) for d in days if d in ten and lo <= d <= hi]

    def ev_T3(days):
        return [(d, HM(9), HM(13), -1, False) for d in days if d in allc and lo <= d <= hi] + \
               [(d, HM(13), HM(16), 1, False) for d in days if d in allc and lo <= d <= hi]

    def ev_R1(days):
        out_ = []
        for r in sorted(refund):
            p = prev_trade_day(days, r)
            if p and lo <= p <= hi:
                out_.append((p, HM(9), HM(16), 1, False))
        return out_

    def ev_F1(days):
        out_ = []
        for f in sorted(fomc):
            p = prev_trade_day(days, f)
            if p and f in days and lo <= f <= hi:
                out_.append((p, HM(14), HM(14), 1, True))
        return out_

    def ev_F2(days):
        return [(d, HM(14), HM(16), 1, False) for d in days if d in fomc and lo <= d <= hi]

    arms = {"T1": ("ZN", ev_T1), "T2": ("ZN", ev_T2), "T3": ("ZN", ev_T3), "R1": ("ZN", ev_R1), "F1": ("ES", ev_F1), "F2": ("ES", ev_F2)}
    report = {"stage": args.stage, "dropped": {"ZN": dz, "ES": de}, "events_available": {"ten_year_auctions": len([d for d in ten if lo <= d <= hi]),
              "coupon_auction_days": len([d for d in allc if lo <= d <= hi]), "fomc": len([d for d in fomc if lo <= d <= hi]), "refunding": len([d for d in refund if lo <= d <= hi])}, "arms": {}}
    for name in args.arms.split(","):
        mk, resolver = arms[name]
        sessions, days = (zn, zdays) if mk == "ZN" else (es, edays)
        spec = SPEC[mk]
        res = {}
        events = resolver(days)
        for cname, ticks in COSTS.items():
            tr = [t for t in (trade(sessions, days, d, a, b, dirn, spec, ticks, nd) for d, a, b, dirn, nd in events) if t]
            res[cname] = summarize(tr)
            if cname == "base":
                with (out / f"{name}_events.csv").open("w", newline="") as fh:
                    w = csv.DictWriter(fh, fieldnames=["date", "gross", "net", "bps"])
                    w.writeheader()
                    w.writerows(tr)
                ev_days = {d for d, *_ in events}
                # baseline: the same window(s) on non-event days, same direction
                shapes = {(a, b, dirn, nd) for _, a, b, dirn, nd in events}
                base = []
                for d in days:
                    if d in ev_days or not (lo <= d <= hi):
                        continue
                    for a, b, dirn, nd in shapes:
                        t = trade(sessions, days, d, a, b, dirn, spec, ticks, nd)
                        if t:
                            base.append(t)
                res["baseline_non_event"] = summarize(base)
                res["event_minus_baseline_t"] = diff_t([t["net"] for t in tr], [t["net"] for t in base])
                # random-day control matching event count
                rng = random.Random(20261203)
                pool = [d for d in days if lo <= d <= hi]
                totals = []
                for _ in range(args.seeds):
                    pick = rng.sample(pool, min(len(events), len(pool)))
                    tot = 0.0
                    for d in pick:
                        for a, b, dirn, nd in shapes:
                            t = trade(sessions, days, d, a, b, dirn, spec, ticks, nd)
                            if t:
                                tot += t["net"]
                            break
                    totals.append(tot)
                totals.sort()
                actual = res["base"].get("sum_net", 0.0)
                res["random_day_control"] = {"seeds": args.seeds, "p5": round(totals[int(0.05 * len(totals))], 2), "p50": round(totals[len(totals) // 2], 2),
                                             "p95": round(totals[int(0.95 * len(totals))], 2), "actual": actual, "percentile": round(sum(1 for x in totals if x < actual) / len(totals), 3)}
                if mk == "ZN" and name in ("T1", "T2"):
                    ptr = [t for t in (trade(es, edays, d, a, b, dirn, SPEC["ES"], 1.0, nd) for d, a, b, dirn, nd in resolver(edays)) if t]
                    res["placebo_ES_same_window"] = summarize(ptr)
        report["arms"][name] = res
    (out / "manifest.json").write_text(json.dumps({"zn": args.zn, "zn_sha256": sha256(args.zn), "es": args.es, "es_sha256": sha256(args.es),
                                                   "auctions": args.auctions, "auctions_sha256": sha256(args.auctions), "fomc": args.fomc, "fomc_sha256": sha256(args.fomc),
                                                   "refunding_rule": "first Wednesday of Feb/May/Aug/Nov (assumption)", "commit": commit, "command": " ".join(sys.argv),
                                                   "generated_utc": stamp, "stage": [str(lo), str(hi)], "spec": SPEC, "costs": COSTS}, indent=2))
    (out / "summary.json").write_text(json.dumps(report, indent=2, default=str))
    print("events available:", report["events_available"])
    for name, r in report["arms"].items():
        b = r["base"]
        print(f"{name}: n={b.get('n')} mean ${b.get('mean_net')} ({b.get('mean_bps')} bps, gross ${b.get('mean_gross')}) t={b.get('t')} win {b.get('win_rate')} sum {b.get('sum_net')} w/o top5 {b.get('net_without_top5')} | "
              f"baseline mean ${r['baseline_non_event'].get('mean_net')} (n={r['baseline_non_event'].get('n')}) diff t={r.get('event_minus_baseline_t')} | random {r['random_day_control']['p95']} pct {r['random_day_control']['percentile']} | stress mean {r['stress'].get('mean_net')}"
              + (f" | ES placebo mean {r['placebo_ES_same_window'].get('mean_net')} t {r['placebo_ES_same_window'].get('t')}" if 'placebo_ES_same_window' in r else ""))
        print("   by year:", b.get("by_year"))
    print("written:", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
