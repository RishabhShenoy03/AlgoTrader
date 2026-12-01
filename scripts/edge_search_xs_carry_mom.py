#!/usr/bin/env python3
"""Experiment 10: cross-sectional carry and 12-1 momentum within asset classes across 23 futures
markets, monthly, 1/sigma legs, 10% target vol. Pre-registered in
docs/research/2026-12-01/EDGE_SEARCH_PREREG_10_XS_CARRY_MOMENTUM.md."""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import math
import random
import subprocess
import sys
from pathlib import Path

import numpy as np
import pandas as pd

sys.path.insert(0, str(Path(__file__).resolve().parent))
from edge_search_trend_carry import SPECS, load_continuous, build_market, VOL_SPAN  # noqa: E402

CLASSES = {"equity": ["ES", "NQ", "RTY", "YM"], "rates": ["ZN", "ZB", "ZF", "ZT"], "fx": ["6E", "6B", "6J", "6A", "6C"],
           "energy_metals": ["CL", "NG", "GC", "SI", "HG", "PL"], "ags": ["ZC", "ZS", "ZW", "LE", "HE"]}
TARGET_VOL = 0.10
STAGES = {"dev": (dt.date(2011, 7, 1), dt.date(2018, 12, 31)), "eval": (dt.date(2019, 1, 1), dt.date(2026, 6, 30))}
SPECS = dict(SPECS, **{"ZT": (2000, 7.8125, 2.51), "6C": (100000, 1.00, 0.96), "PL": (50, 5.0, 2.51), "HE": (400, 10.0, 2.51)})


def sha256(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def month_ends(dates):
    out = []
    for i in range(len(dates) - 1):
        if (dates[i].year, dates[i].month) != (dates[i + 1].year, dates[i + 1].month):
            out.append(dates[i])
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--continuous-csv", required=True)
    ap.add_argument("--map", required=True)
    ap.add_argument("--gc-daily-csv", required=True)
    ap.add_argument("--stage", choices=STAGES, required=True)
    ap.add_argument("--capital", type=float, default=100_000)
    ap.add_argument("--seeds", type=int, default=500)
    ap.add_argument("--out", default="research/edge-search/runs")
    args = ap.parse_args()
    raw = load_continuous(args.continuous_csv, args.map, args.gc_daily_csv)
    markets = {r: build_market(r, p) for r, p in raw.items() if 0 in p and 1 in p}
    all_m = [m for cls in CLASSES.values() for m in cls if m in markets]
    classes = {k: [m for m in v if m in markets] for k, v in CLASSES.items()}
    # daily panel
    ret = pd.DataFrame({m: markets[m]["ret"] for m in all_m}).sort_index()
    price = pd.DataFrame({m: markets[m]["price"] for m in all_m}).reindex(ret.index).ffill()
    carry = pd.DataFrame({m: markets[m]["carry"] for m in all_m}).reindex(ret.index).ffill().ewm(span=90).mean()
    vol = ret.ewm(span=VOL_SPAN).std() * math.sqrt(252)
    cum = ret.cumsum()
    mom = cum.shift(21) - cum.shift(252)  # 12-1 months on trading days
    dates = list(ret.index)
    lo, hi = STAGES[args.stage]
    mes = [d for d in month_ends(dates) if lo <= d <= hi]
    stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out = Path(args.out) / f"xs_carry_mom_{args.stage}_{stamp}"
    out.mkdir(parents=True, exist_ok=False)
    try:
        commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    except Exception:
        commit = "unknown"

    def weights_from_scores(score_row, vol_row, rng=None, long_only=False, ts=False):
        """Return dict market -> target weight (fraction of capital notional), class-neutral thirds."""
        w = {}
        for cls, ms in classes.items():
            avail = [m for m in ms if np.isfinite(score_row.get(m, np.nan)) and np.isfinite(vol_row.get(m, np.nan)) and vol_row[m] > 0]
            if len(avail) < 3:
                continue
            if long_only:
                picks = [(m, 1) for m in avail]
            elif ts:
                picks = [(m, 1 if score_row[m] > 0 else -1) for m in avail]
            else:
                order = sorted(avail, key=lambda m: score_row[m])
                if rng is not None:
                    rng.shuffle(order)
                k = max(1, len(avail) // 3)
                picks = [(m, -1) for m in order[:k]] + [(m, 1) for m in order[-k:]]
            # equal ex-ante vol per leg, equal class risk
            inv = {m: 1.0 / vol_row[m] for m, _ in picks}
            tot = sum(inv.values())
            for m, s in picks:
                w[m] = s * inv[m] / tot / len(classes)
        # scale to target vol assuming independence across legs (ex-ante proxy)
        ex_vol = math.sqrt(sum((w[m] * vol_row[m]) ** 2 for m in w)) if w else 0.0
        if ex_vol > 0:
            scale = TARGET_VOL / ex_vol
            w = {m: v * scale for m, v in w.items()}
        return w

    def run(score_df, label, rng=None, long_only=False, ts=False, tick_mult=1.0):
        daily = pd.Series(0.0, index=ret.index)
        cost_total, turn = 0.0, 0.0
        w_prev = {}
        per_cls = {c: pd.Series(0.0, index=ret.index) for c in classes}
        for i, d in enumerate(mes):
            nxt = mes[i + 1] if i + 1 < len(mes) else None
            w = weights_from_scores(score_df.loc[d], vol.loc[d], rng=rng, long_only=long_only, ts=ts)
            # costs on weight changes (round trip cost per contract scaled by notional)
            for m in set(w) | set(w_prev):
                dw = abs(w.get(m, 0.0) - w_prev.get(m, 0.0))
                if dw > 0:
                    mult, tick_usd, fee = SPECS[m]
                    contracts = dw * args.capital / (price.loc[d, m] * mult)
                    cost_total += contracts * (fee + tick_mult * tick_usd)
                    turn += dw
            w_prev = w
            # hold through next month-end
            span = ret.loc[(ret.index > d) & (ret.index <= (nxt if nxt else hi))]
            for m, wm in w.items():
                contrib = wm * (np.exp(span[m].fillna(0.0)) - 1)
                daily.loc[span.index] += contrib
                for c, ms in classes.items():
                    if m in ms:
                        per_cls[c].loc[span.index] += contrib
        daily = daily.loc[(daily.index >= lo) & (daily.index <= hi)]
        years = (daily.index[-1] - daily.index[0]).days / 365.25
        daily = daily - (cost_total / args.capital) / len(daily)  # spread costs evenly for Sharpe
        sharpe = daily.mean() / daily.std() * math.sqrt(252) if daily.std() > 0 else float("nan")
        eq = (1 + daily).cumprod()
        dd = float((eq / eq.cummax() - 1).min())
        res = {"sharpe": round(float(sharpe), 3), "ann_return": round(float(daily.mean() * 252), 4), "ann_vol": round(float(daily.std() * math.sqrt(252)), 4),
               "max_dd": round(dd, 4), "cost_pct_per_year": round(cost_total / args.capital / years, 4), "turnover_per_year": round(turn / years, 2),
               "by_year": {y: round(float(daily[daily.index.map(lambda x: x.year == y)].sum()), 4) for y in sorted({x.year for x in daily.index})}}
        if not long_only and rng is None:
            res["class_gross_sharpe"] = {c: (round(float(s.loc[daily.index].mean() / s.loc[daily.index].std() * math.sqrt(252)), 2) if s.loc[daily.index].std() > 0 else None) for c, s in per_cls.items()}
            res["n_positive_classes"] = sum(1 for v in res["class_gross_sharpe"].values() if v and v > 0)
        return res, daily

    report = {"stage": args.stage, "markets": all_m}
    for name, score in (("X1_carry", carry), ("X2_mom_12_1", mom)):
        for tm, lab in ((1.0, "1x"), (3.0, "3x")):
            report[f"{name}_{lab}"], d = run(score, name, tick_mult=tm)
            if lab == "1x":
                d.to_csv(out / f"{name}_daily.csv", header=["ret"])
    # X3: average of the two daily return streams (50/50 risk, both at 10% target)
    d1 = pd.read_csv(out / "X1_carry_daily.csv", index_col=0)["ret"]
    d2 = pd.read_csv(out / "X2_mom_12_1_daily.csv", index_col=0)["ret"]
    d3 = (d1 + d2) / 2
    sh = d3.mean() / d3.std() * math.sqrt(252)
    report["X3_carry_mom_50_50_1x"] = {"sharpe": round(float(sh), 3), "ann_return": round(float(d3.mean() * 252), 4), "ann_vol": round(float(d3.std() * math.sqrt(252)), 4)}
    report["control_ts_carry"], _ = run(carry, "tsc", ts=True)
    report["control_ts_mom"], _ = run(mom, "tsm", ts=True)
    report["control_long_only_equal_risk"], _ = run(carry, "lo", long_only=True)
    rs = []
    for s in range(args.seeds):
        r_, _ = run(carry, "rand", rng=random.Random(s))
        rs.append(r_["sharpe"])
    rs.sort()
    report["control_random_ranking"] = {"seeds": args.seeds, "p10": rs[int(0.1 * len(rs))], "p50": rs[len(rs) // 2], "p90": rs[int(0.9 * len(rs))],
                                        "X1_percentile": round(sum(1 for x in rs if x < report["X1_carry_1x"]["sharpe"]) / len(rs), 3),
                                        "X2_percentile": round(sum(1 for x in rs if x < report["X2_mom_12_1_1x"]["sharpe"]) / len(rs), 3)}
    (out / "manifest.json").write_text(json.dumps({"continuous_csv": args.continuous_csv, "sha256": sha256(args.continuous_csv), "map": args.map,
                                                   "gc_daily_csv": args.gc_daily_csv, "commit": commit, "command": " ".join(sys.argv),
                                                   "generated_utc": stamp, "stage": [str(lo), str(hi)], "target_vol": TARGET_VOL, "classes": classes}, indent=2))
    (out / "summary.json").write_text(json.dumps(report, indent=2, default=str))
    for k in ("X1_carry_1x", "X1_carry_3x", "X2_mom_12_1_1x", "X2_mom_12_1_3x", "X3_carry_mom_50_50_1x", "control_ts_carry", "control_ts_mom", "control_long_only_equal_risk"):
        v = report[k]
        print(f"{k:<30} Sharpe {v['sharpe']:>6}  ret {v['ann_return']:>7.2%}  vol {v['ann_vol']:>6.2%}" + (f"  DD {v['max_dd']:>7.2%}  cost/yr {v['cost_pct_per_year']:.2%}  turnover/yr {v['turnover_per_year']}" if 'max_dd' in v else "") + (f"  classes+ {v.get('n_positive_classes')} {v.get('class_gross_sharpe')}" if 'class_gross_sharpe' in v else ""))
    print("random ranking:", report["control_random_ranking"])
    print("X1 by year:", report["X1_carry_1x"]["by_year"]); print("X2 by year:", report["X2_mom_12_1_1x"]["by_year"])
    print("written:", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
