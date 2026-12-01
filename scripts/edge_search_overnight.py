#!/usr/bin/env python3
"""Experiment 4, arms O1/O2: overnight (close -> next open) vs intraday (open -> close) on an ETF.

Pre-registered in docs/research/2026-12-01/EDGE_SEARCH_PREREG_4_OVERNIGHT.md. 100 shares,
buy at the official close (MOC) and sell at the next official open (MOO), every session.
Reports the intraday leg, buy-and-hold and the decomposition alongside. Dollar and bps per trade.
"""
from __future__ import annotations

import argparse
import csv
import datetime as dt
import hashlib
import json
import math
import statistics
import subprocess
import sys
from pathlib import Path

SHARES = 100
COSTS = {"base": {"fee": 1.00, "slip_per_share": 0.005}, "stress": {"fee": 1.00, "slip_per_share": 0.02}}
STAGES = {"dev": (dt.date(2000, 1, 3), dt.date(2015, 12, 31)), "eval": (dt.date(2016, 1, 1), dt.date(2026, 6, 30))}


def sha256(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()


def load(path: Path):
    rows = []
    with path.open() as fh:
        for r in csv.DictReader(fh):
            d = dt.datetime.strptime(r["date"][:10], "%Y-%m-%d").date()
            rows.append({"date": d, "o": float(r["open"]), "c": float(r["close"])})
    rows.sort(key=lambda x: x["date"])
    return rows


def summarize(vals):
    n = len(vals)
    if n < 2:
        return {"n": n}
    m, sd = statistics.fmean(vals), statistics.stdev(vals)
    peak = run = dd = 0.0
    for x in vals:
        run += x
        peak = max(peak, run)
        dd = max(dd, peak - run)
    top5 = sum(sorted(vals, reverse=True)[:5])
    return {"n": n, "sum": round(sum(vals), 2), "mean": round(m, 4), "sd": round(sd, 3),
            "t": round(m / (sd / math.sqrt(n)), 2) if sd > 0 else None, "max_dd": round(dd, 2),
            "win_rate": round(sum(1 for x in vals if x > 0) / n, 3), "sum_without_top5": round(sum(vals) - top5, 2)}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", required=True)
    ap.add_argument("--label", required=True)
    ap.add_argument("--stage", choices=STAGES, required=True)
    ap.add_argument("--exclude-years", default="", help="comma list of years with unreliable opens")
    ap.add_argument("--notional", type=float, default=0.0,
                    help="if > 0, shares = floor(notional / previous close) each session (experiment 5); else fixed 100")
    ap.add_argument("--out", default="research/edge-search/runs")
    args = ap.parse_args()
    SEC_FEE = 0.0000278  # on sells, fraction of value
    data = Path(args.data)
    bars = load(data)
    lo, hi = STAGES[args.stage]
    excl = {int(y) for y in args.exclude_years.split(",") if y.strip()}
    stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out = Path(args.out) / f"overnight_{args.label}_{args.stage}_{stamp}"
    out.mkdir(parents=True, exist_ok=False)
    try:
        commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    except Exception:
        commit = "unknown"

    report = {"label": args.label, "stage": args.stage, "shares": SHARES}
    trades_base = []
    for cname, cost in COSTS.items():
        on_usd, on_bps, day_usd, day_bps, bh_usd = [], [], [], [], []
        per_side = cost["fee"] + cost["slip_per_share"] * SHARES
        for prev, cur in zip(bars, bars[1:]):
            if not (lo <= cur["date"] <= hi) or cur["date"].year in excl or prev["date"].year in excl:
                continue
            shares = SHARES
            if args.notional > 0:
                shares = int(args.notional // prev["c"])

                def side_cost(price, sell):
                    commission = min(max(0.005 * shares, 1.00), 0.01 * price * shares)
                    return commission + cost["slip_per_share"] * shares + (SEC_FEE * price * shares if sell else 0.0)
                cost_on = side_cost(prev["c"], False) + side_cost(cur["o"], True)
                cost_day = side_cost(cur["o"], False) + side_cost(cur["c"], True)
            else:
                cost_on = cost_day = 2 * per_side
            # overnight: buy prev close, sell today's open
            gross_on = (cur["o"] - prev["c"]) * shares
            net_on = gross_on - cost_on
            on_usd.append(net_on)
            on_bps.append(net_on / (prev["c"] * shares) * 1e4)
            # intraday: buy today's open, sell today's close
            gross_day = (cur["c"] - cur["o"]) * shares
            net_day = gross_day - cost_day
            day_usd.append(net_day)
            day_bps.append(net_day / (cur["o"] * shares) * 1e4)
            bh_usd.append((cur["c"] - prev["c"]) * shares)
            if cname == "base":
                trades_base.append({"date": cur["date"], "prev_close": prev["c"], "open": cur["o"], "close": cur["c"],
                                    "overnight_gross": round(gross_on, 2), "overnight_net": round(net_on, 2),
                                    "intraday_gross": round(gross_day, 2), "intraday_net": round(net_day, 2)})
        report[cname] = {
            "cost_per_side_usd": per_side,
            "overnight_usd": summarize(on_usd), "overnight_bps": summarize(on_bps),
            "intraday_usd": summarize(day_usd), "intraday_bps": summarize(day_bps),
            "buy_and_hold_close_to_close_usd": summarize(bh_usd),
            "by_year_overnight_net_usd": {y: round(sum(t["overnight_net"] for t in trades_base if t["date"].year == y), 2)
                                          for y in sorted({t["date"].year for t in trades_base})} if cname == "base" else None,
        }
    with (out / "trades_base.csv").open("w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=list(trades_base[0].keys()))
        w.writeheader()
        w.writerows(trades_base)
    (out / "manifest.json").write_text(json.dumps({"data": str(data), "data_sha256": sha256(data), "commit": commit,
                                                   "command": " ".join(sys.argv), "generated_utc": stamp, "costs": COSTS,
                                                   "stage_dates": [str(lo), str(hi)], "excluded_years": sorted(excl)}, indent=2))
    (out / "summary.json").write_text(json.dumps(report, indent=2, default=str))
    b = report["base"]
    print(f"{args.label} {args.stage}: overnight net {b['overnight_usd']['sum']} USD ({b['overnight_bps']['mean']} bps/trade, t={b['overnight_bps']['t']}, n={b['overnight_usd']['n']}) "
          f"| intraday net {b['intraday_usd']['sum']} ({b['intraday_bps']['mean']} bps, t={b['intraday_bps']['t']}) "
          f"| buy&hold {b['buy_and_hold_close_to_close_usd']['sum']} | stress overnight {report['stress']['overnight_usd']['sum']} (t={report['stress']['overnight_bps']['t']})")
    print("written:", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
