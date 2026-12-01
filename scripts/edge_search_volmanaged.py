#!/usr/bin/env python3
"""Experiment 7: volatility-managed SPY (Moreira & Muir 2017) with a cap, monthly rebalance,
T-bill cash leg, equal-volatility static-mix benchmark. Pre-registered in
docs/research/2026-12-01/EDGE_SEARCH_PREREG_7_VOLMANAGED_SPY.md."""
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
from collections import defaultdict
from pathlib import Path

BASE = 100_000.0
MARGIN_SPREAD = 0.015
SEC_FEE = 0.0000278
COSTS = {"base": 0.005, "stress": 0.02}
DEV = (dt.date(1993, 2, 1), dt.date(2010, 12, 31))
EVAL = (dt.date(2011, 1, 1), dt.date(2026, 6, 30))


def sha256(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def load_bars(path):
    rows = []
    with open(path) as fh:
        for r in csv.DictReader(fh):
            rows.append({"date": dt.date.fromisoformat(r["date"][:10]), "o": float(r["open"]), "c": float(r["close"])})
    rows.sort(key=lambda x: x["date"])
    return rows


def load_divs(path):
    out = {}
    with open(path) as fh:
        for r in csv.DictReader(fh):
            out[dt.date.fromisoformat(r["ex_date"])] = float(r["amount"])
    return out


def load_tbill(path):
    out = {}
    for line in Path(path).read_text().splitlines()[1:]:
        d, v = line.split(",")[:2]
        try:
            out[dt.date.fromisoformat(d)] = float(v) / 100.0
        except ValueError:
            pass
    return out


def side_cost(price, shares, slip, sell):
    if shares == 0:
        return 0.0
    commission = min(max(0.005 * shares, 1.00), 0.01 * price * shares)
    return commission + slip * shares + (SEC_FEE * price * shares if sell else 0.0)


def month_key(d):
    return (d.year, d.month)


def realized_var_by_month(bars):
    rv = defaultdict(float)
    for a, b in zip(bars, bars[1:]):
        rv[month_key(b["date"])] += math.log(b["c"] / a["c"]) ** 2
    return rv


def simulate(bars, divs, tbill, weight_for_month, slip, start, end):
    """Monthly rebalance to weight_for_month(month_key) at the first open of each month.
    Returns daily equity list [(date, equity, weight)] and trade count."""
    idx = [i for i, b in enumerate(bars) if start <= b["date"] <= end]
    i0, i1 = idx[0], idx[-1]
    cash, shares, w_now, trades = BASE, 0, 0.0, 0
    curve, last_rate, cur_month = [], 0.0, None
    for i in range(i0, i1 + 1):
        b = bars[i]
        mk = month_key(b["date"])
        if mk != cur_month:
            # first session of a new month: rebalance at the open
            cur_month = mk
            w = weight_for_month(mk)
            if w is not None:
                equity = cash + shares * b["o"]
                target = int((w * equity) // b["o"])
                delta = target - shares
                if delta > 0:
                    cash -= delta * b["o"] + side_cost(b["o"], delta, slip, False)
                    trades += 1
                elif delta < 0:
                    cash += -delta * b["o"] - side_cost(b["o"], -delta, slip, True)
                    trades += 1
                shares = target
                w_now = w
        if b["date"] in divs and shares > 0 and i > i0:
            cash += divs[b["date"]] * shares
        # cash interest or margin cost to the next session
        if i + 1 <= i1:
            last_rate = tbill.get(b["date"], last_rate)
            days = (bars[i + 1]["date"] - b["date"]).days
            if cash >= 0:
                cash *= 1 + last_rate / 360.0 * days
            else:
                cash *= 1 + (last_rate + MARGIN_SPREAD) / 360.0 * days
        curve.append((b["date"], cash + shares * b["c"], w_now))
    return curve, trades


def metrics(curve, tbill):
    dates = [d for d, _, _ in curve]
    vals = [v for _, v, _ in curve]
    rets, ex, last_rate = [], [], 0.0
    for i in range(1, len(vals)):
        r = vals[i] / vals[i - 1] - 1
        last_rate = tbill.get(dates[i - 1], last_rate)
        rets.append(r)
        ex.append(r - last_rate / 360.0 * (dates[i] - dates[i - 1]).days)
    years = (dates[-1] - dates[0]).days / 365.25
    vol = statistics.stdev(rets) * math.sqrt(252)
    sharpe = statistics.fmean(ex) * 252 / vol if vol > 0 else float("nan")
    peak, dd = -1e18, 0.0
    for v in vals:
        peak = max(peak, v)
        dd = max(dd, 1 - v / peak)
    by_year = {}
    for y in sorted({d.year for d in dates}):
        ys = [v for d, v, _ in curve if d.year == y]
        prev = [v for d, v, _ in curve if d.year < y]
        base = prev[-1] if prev else ys[0]
        by_year[y] = round(ys[-1] / base - 1, 4)
    ws = [w for _, _, w in curve]
    return {"cagr": round((vals[-1] / vals[0]) ** (1 / years) - 1, 4), "vol": round(vol, 4), "sharpe": round(sharpe, 3),
            "max_dd": round(dd, 4), "worst_year": min(by_year.values()), "by_year": by_year,
            "avg_weight": round(statistics.fmean(ws), 3), "min_weight": round(min(ws), 3), "max_weight": round(max(ws), 3)}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", required=True)
    ap.add_argument("--dividends", required=True)
    ap.add_argument("--tbill", required=True)
    ap.add_argument("--out", default="research/edge-search/runs")
    args = ap.parse_args()
    bars = load_bars(args.data)
    divs = load_divs(args.dividends)
    tbill = load_tbill(args.tbill)
    rv = realized_var_by_month(bars)
    months = sorted(rv)

    def prev_month(mk):
        y, m = mk
        return (y - 1, 12) if m == 1 else (y, m - 1)

    # c: uncapped weight averages 1.0 over development months (using previous month's RV)
    dev_months = [mk for mk in months if DEV[0] <= dt.date(mk[0], mk[1], 1) <= DEV[1] and prev_month(mk) in rv]
    c = len(dev_months) / sum(1.0 / rv[prev_month(mk)] for mk in dev_months)

    stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out = Path(args.out) / f"volmanaged_SPY_{stamp}"
    out.mkdir(parents=True, exist_ok=False)
    try:
        commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    except Exception:
        commit = "unknown"
    report = {"c": c, "dev_months": len(dev_months)}

    def arm_weight(cap):
        return lambda mk: (min(cap, c / rv[prev_month(mk)]) if prev_month(mk) in rv else None)

    for stage, (s, e) in (("dev", DEV), ("eval", EVAL)):
        report[stage] = {}
        for cname, slip in COSTS.items():
            res = {}
            # buy and hold and T-bills
            bh, _ = simulate(bars, divs, tbill, lambda mk: 1.0, slip, s, e)
            res["buy_and_hold"] = metrics(bh, tbill)
            tb, _ = simulate(bars, divs, tbill, lambda mk: 0.0, slip, s, e)
            res["tbills"] = metrics(tb, tbill)
            for arm, cap in (("V1_cap1.0", 1.0), ("V2_cap1.5", 1.5)):
                curve, trades = simulate(bars, divs, tbill, arm_weight(cap), slip, s, e)
                m = metrics(curve, tbill)
                m["round_trips_per_year"] = round(trades / 2 / ((e - s).days / 365.25), 2)
                # equal-vol static mix: weight set on development vol, frozen
                if stage == "dev":
                    dev_vol = m["vol"]
                    lo_w, hi_w = 0.0, 1.5
                    for _ in range(25):
                        mid = (lo_w + hi_w) / 2
                        cm, _ = simulate(bars, divs, tbill, lambda mk, w=mid: w, slip, s, e)
                        if metrics(cm, tbill)["vol"] < dev_vol:
                            lo_w = mid
                        else:
                            hi_w = mid
                    report.setdefault("equal_vol_weight", {})[f"{arm}_{cname}"] = round((lo_w + hi_w) / 2, 4)
                    report.setdefault("avg_weight_dev", {})[f"{arm}_{cname}"] = m["avg_weight"]
                w_eq = report["equal_vol_weight"][f"{arm}_{cname}"]
                w_avg = report["avg_weight_dev"][f"{arm}_{cname}"]
                eq_curve, _ = simulate(bars, divs, tbill, lambda mk, w=w_eq: w, slip, s, e)
                av_curve, _ = simulate(bars, divs, tbill, lambda mk, w=w_avg: w, slip, s, e)
                res[arm] = {"strategy": m, "equal_vol_static_mix": {"weight": w_eq, **metrics(eq_curve, tbill)},
                            "avg_weight_static_mix": {"weight": w_avg, **metrics(av_curve, tbill)}}
                if stage == "eval" and cname == "base":
                    with (out / f"{arm}_eval_equity.csv").open("w", newline="") as fh:
                        w = csv.writer(fh)
                        w.writerow(["date", "equity", "weight"])
                        w.writerows([(d, round(v, 2), round(wt, 4)) for d, v, wt in curve])
            report[stage][cname] = res
    (out / "manifest.json").write_text(json.dumps({"data": args.data, "data_sha256": sha256(args.data), "dividends": args.dividends,
                                                   "tbill": args.tbill, "commit": commit, "command": " ".join(sys.argv),
                                                   "generated_utc": stamp, "c": c, "dev": [str(DEV[0]), str(DEV[1])],
                                                   "eval": [str(EVAL[0]), str(EVAL[1])], "margin_spread": MARGIN_SPREAD,
                                                   "costs": COSTS}, indent=2))
    (out / "summary.json").write_text(json.dumps(report, indent=2, default=str))
    for stage in ("dev", "eval"):
        r = report[stage]["base"]
        print(f"== {stage} (base cost) ==")
        print(f"  buy&hold: CAGR {r['buy_and_hold']['cagr']:.2%} vol {r['buy_and_hold']['vol']:.1%} Sharpe {r['buy_and_hold']['sharpe']} DD {r['buy_and_hold']['max_dd']:.1%}")
        for arm in ("V1_cap1.0", "V2_cap1.5"):
            a = r[arm]
            s_, e_, v_ = a["strategy"], a["equal_vol_static_mix"], a["avg_weight_static_mix"]
            print(f"  {arm}: CAGR {s_['cagr']:.2%} vol {s_['vol']:.1%} Sharpe {s_['sharpe']} DD {s_['max_dd']:.1%} avg w {s_['avg_weight']} [{s_['min_weight']},{s_['max_weight']}] RT/yr {s_['round_trips_per_year']}")
            print(f"     equal-vol mix w={e_['weight']:.3f}: CAGR {e_['cagr']:.2%} vol {e_['vol']:.1%} Sharpe {e_['sharpe']} DD {e_['max_dd']:.1%} | avg-w mix w={v_['weight']:.3f}: Sharpe {v_['sharpe']} DD {v_['max_dd']:.1%}")
    print("written:", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
