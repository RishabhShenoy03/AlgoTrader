#!/usr/bin/env python3
"""Experiment 2: 12-month time-series momentum on daily GC bars, pre-registered in
docs/research/2026-12-01/EDGE_SEARCH_PREREG_2_DAILY.md. Open-to-open accounting, 1 MGC."""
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

UTC = dt.timezone.utc
MULT, TICK = 10.0, 0.1
COSTS = {"base": {"fee": 0.96, "ticks": 1.0}, "stress": {"fee": 1.20, "ticks": 3.0}}
STAGES = {"dev": (dt.date(2001, 9, 3), dt.date(2015, 12, 31)), "eval": (dt.date(2016, 1, 1), dt.date(2026, 11, 27))}
LOOKBACK = 252
ROLL_MONTHS = {1, 3, 5, 7, 9, 11}
ROLL_GAP_PCT = 0.75


def sha256(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()


def round_adverse(price, buy):
    u = price / TICK
    return (math.ceil(u - 1e-9) if buy else math.floor(u + 1e-9)) * TICK


def fill(price, buy, ticks):
    return round_adverse(price + (ticks * TICK if buy else -ticks * TICK), buy)


def load(path: Path):
    rows = []
    with path.open() as fh:
        for r in csv.DictReader(fh):
            d = dt.datetime.strptime(r["date"], "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)
            # Yahoo stamps the daily bar at 04:00/05:00Z of the session's calendar date (ET midnight).
            rows.append({"date": (d - dt.timedelta(hours=1)).astimezone(dt.timezone(dt.timedelta(hours=-5))).date(),
                         "o": float(r["open"]), "h": float(r["high"]), "l": float(r["low"]), "c": float(r["close"])})
    rows.sort(key=lambda x: x["date"])
    out, seen = [], set()
    for r in rows:
        if r["date"] in seen or r["o"] <= 0 or r["c"] <= 0:
            continue
        seen.add(r["date"])
        out.append(r)
    return out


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
    return {"n": n, "sum": round(sum(vals), 2), "mean": round(m, 2), "sd": round(sd, 2),
            "t": round(m / (sd / math.sqrt(n)), 2) if sd > 0 else None, "max_dd": round(dd, 2),
            "win_rate": round(sum(1 for x in vals if x > 0) / n, 3)}


def ols_t(xs, ys):
    n = len(xs)
    mx, my = statistics.fmean(xs), statistics.fmean(ys)
    sxx = sum((x - mx) ** 2 for x in xs)
    if n < 3 or sxx == 0:
        return None, None
    b = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sxx
    a = my - b * mx
    se = math.sqrt(sum((y - a - b * x) ** 2 for x, y in zip(xs, ys)) / (n - 2) / sxx)
    return round(b, 4), (round(b / se, 2) if se > 0 else None)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", required=True)
    ap.add_argument("--stage", choices=STAGES, required=True)
    ap.add_argument("--out", default="research/edge-search/runs")
    args = ap.parse_args()
    data = Path(args.data)
    bars = load(data)
    lo, hi = STAGES[args.stage]
    idx = {b["date"]: i for i, b in enumerate(bars)}

    # Roll-gap estimate per day: open vs previous close gap in the last 5 business days of roll months.
    roll_days = set()
    by_month = {}
    for i, b in enumerate(bars):
        by_month.setdefault((b["date"].year, b["date"].month), []).append(i)
    for (y, mth), ids in by_month.items():
        if mth in ROLL_MONTHS:
            for i in ids[-5:]:
                if i > 0 and abs(bars[i]["o"] / bars[i - 1]["c"] - 1) * 100 > ROLL_GAP_PCT:
                    roll_days.add(i)

    # Month-end signal dates inside the stage, with a 252-bar history available.
    month_ends = []
    for (y, mth), ids in sorted(by_month.items()):
        i = ids[-1]
        if lo <= bars[i]["date"] <= hi and i >= LOOKBACK and i + 1 < len(bars):
            month_ends.append(i)

    def run(cost):
        months, pos, trades = [], 0, 0
        for k, i in enumerate(month_ends):
            sig = bars[i]["c"] - bars[i - LOOKBACK]["c"]
            new_pos = 1 if sig > 0 else (-1 if sig < 0 else pos)
            entry_i = i + 1
            exit_i = month_ends[k + 1] + 1 if k + 1 < len(month_ends) else min(i + 22, len(bars) - 1)
            if exit_i <= entry_i or exit_i >= len(bars):
                continue
            o_in, o_out = bars[entry_i]["o"], bars[exit_i]["o"]
            gross = new_pos * (o_out - o_in) * MULT
            # cost only when the position changes (entering, flipping); a flip costs two round trips' sides
            sides = 0 if new_pos == pos else (2 if pos == 0 else 4)
            slip = sum(abs(fill(o_in, s, cost["ticks"]) - o_in) for s in ([True] if new_pos == 1 else [False])) * MULT * (sides / 2)
            net = gross - sides * cost["fee"] - slip
            roll_contrib = sum(new_pos * (bars[j]["o"] - bars[j - 1]["c"]) * MULT for j in range(entry_i + 1, exit_i + 1) if j in roll_days)
            months.append({"signal_date": bars[i]["date"], "entry": bars[entry_i]["date"], "exit": bars[exit_i]["date"],
                           "pos": new_pos, "sig": round(sig, 2), "open_in": o_in, "open_out": o_out, "gross": round(gross, 2),
                           "net": round(net, 2), "roll_gap_contrib": round(roll_contrib, 2),
                           "always_long": round((o_out - o_in) * MULT, 2)})
            trades += 1 if sides else 0
            pos = new_pos
        return months, trades

    stamp = dt.datetime.now(UTC).strftime("%Y%m%dT%H%M%SZ")
    out = Path(args.out) / f"daily_{args.stage}_{stamp}"
    out.mkdir(parents=True, exist_ok=False)
    try:
        commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    except Exception:
        commit = "unknown"
    report = {"stage": args.stage, "months": len(month_ends), "first_signal": str(bars[month_ends[0]]["date"]),
              "last_signal": str(bars[month_ends[-1]]["date"]), "roll_days_flagged_in_series": len(roll_days)}
    for cname, cost in COSTS.items():
        months, switches = run(cost)
        nets = [m["net"] for m in months]
        res = summarize(nets)
        res["position_changes"] = switches
        res["months_long"] = sum(1 for m in months if m["pos"] == 1)
        res["long_months_net"] = round(sum(m["net"] for m in months if m["pos"] == 1), 2)
        res["short_months_net"] = round(sum(m["net"] for m in months if m["pos"] == -1), 2)
        res["roll_gap_contrib"] = round(sum(m["roll_gap_contrib"] for m in months), 2)
        res["net_ex_roll_gap"] = round(sum(nets) - res["roll_gap_contrib"], 2)
        res["always_long"] = summarize([m["always_long"] for m in months])
        res["always_long"]["roll_gap_contrib"] = round(sum(sum((bars[j]["o"] - bars[j - 1]["c"]) * MULT for j in range(idx[m["entry"]] + 1, idx[m["exit"]] + 1) if j in roll_days) for m in months), 2)
        b, t = ols_t([m["pos"] for m in months], [m["always_long"] for m in months])
        res["predictive_ols_slope_usd"], res["predictive_ols_t"] = b, t
        report[cname] = res
        if cname == "base":
            with (out / "T1_base_months.csv").open("w", newline="") as fh:
                w = csv.DictWriter(fh, fieldnames=list(months[0].keys()))
                w.writeheader()
                w.writerows(months)
            report["by_year_base"] = {y: round(sum(m["net"] for m in months if m["entry"].year == y), 2) for y in sorted({m["entry"].year for m in months})}
    (out / "manifest.json").write_text(json.dumps({"stage": args.stage, "data": str(data), "data_sha256": sha256(data), "commit": commit,
                                                   "command": " ".join(sys.argv), "generated_utc": stamp, "costs": COSTS,
                                                   "lookback": LOOKBACK, "roll_gap_pct": ROLL_GAP_PCT}, indent=2))
    (out / "summary.json").write_text(json.dumps(report, indent=2, default=str))
    print(json.dumps(report, indent=2, default=str))
    print("written:", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
