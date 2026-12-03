#!/usr/bin/env python3
"""Experiment 12: cash-secured rolling 4-week SPY put-writing on DoltHub chains, validated per
cycle against the Cboe PUT index. Pre-registered (with data amendment) in
docs/research/2026-12-01/EDGE_SEARCH_PREREG_12_SPY_PUT_WRITE.md."""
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

COMMISSION, FEES = 0.65, 0.10
STAGES = {"dev": (dt.date(2019, 3, 1), dt.date(2022, 12, 31)), "eval": (dt.date(2023, 1, 1), dt.date(2026, 6, 30)),
          "all": (dt.date(2019, 3, 1), dt.date(2026, 6, 30))}
CYCLES_PER_YEAR = 13


def sha256(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def load_daily(path, col="close"):
    out = {}
    with open(path) as fh:
        for r in csv.DictReader(fh):
            out[dt.date.fromisoformat(r["date"][:10])] = float(r[col])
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


def on_or_before(series, d, back=6):
    for k in range(back + 1):
        v = series.get(d - dt.timedelta(days=k))
        if v is not None:
            return v, d - dt.timedelta(days=k)
    return None, None


def pick_put(puts, spot, mode, otm=0.0):
    valid = [p for p in puts if p["bid"] > 0 and p["ask"] >= p["bid"]]
    if not valid:
        return None
    if otm > 0:
        # experiment 14: strike closest to spot x (1 - otm), must be below spot
        target = spot * (1 - otm)
        below = [p for p in valid if p["strike"] < spot]
        return min(below, key=lambda p: abs(p["strike"] - target)) if below else None
    if mode == "atm":
        below = [p for p in valid if p["strike"] <= spot]
        return max(below, key=lambda p: p["strike"]) if below else min(valid, key=lambda p: abs(p["strike"] - spot))
    return min(valid, key=lambda p: abs(p["delta"] + 0.30))


def stats(xs, per_year):
    n = len(xs)
    m, sd = statistics.fmean(xs), statistics.stdev(xs)
    eq, peak, dd = 1.0, 1.0, 0.0
    for x in xs:
        eq *= 1 + x
        peak = max(peak, eq)
        dd = max(dd, 1 - eq / peak)
    years = n / per_year
    return {"n": n, "cagr": round(eq ** (1 / years) - 1, 4), "ann_vol": round(sd * math.sqrt(per_year), 4),
            "sharpe_raw": round(m / sd * math.sqrt(per_year), 3), "max_dd": round(dd, 4), "worst": round(min(xs), 4), "mean_pct": round(m * 100, 3)}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--chains", required=True)
    ap.add_argument("--spy", required=True)
    ap.add_argument("--tbill", required=True)
    ap.add_argument("--put-index", required=True)
    ap.add_argument("--stage", choices=list(STAGES), required=True)
    ap.add_argument("--otm", type=float, default=0.0, help="experiment 14: OTM fraction for the strike (0 = ATM/delta arms)")
    ap.add_argument("--cycles-per-year", type=float, default=CYCLES_PER_YEAR)
    ap.add_argument("--out", default="research/edge-search/runs")
    args = ap.parse_args()
    global CYCLES_PER_YEAR
    CYCLES_PER_YEAR = args.cycles_per_year
    cycles = [c for c in json.loads(Path(args.chains).read_text())["cycles"] if c.get("puts") and c.get("expiration")]
    spy = load_daily(args.spy)
    tbill = load_tbill(args.tbill)
    put_idx = load_daily(args.put_index)
    lo, hi = STAGES[args.stage]
    stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out = Path(args.out) / f"put_write_{args.stage}_{stamp}"
    out.mkdir(parents=True, exist_ok=False)
    try:
        commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    except Exception:
        commit = "unknown"
    report = {"stage": args.stage, "arms": {}}
    sel = [c for c in cycles if lo <= dt.date.fromisoformat(c["snapshot"]) <= hi]
    arms_to_run = (("atm", 0.0), ("atm_stress", 0.05), ("d30", 0.0)) if args.otm == 0 else ((f"otm{int(args.otm * 100)}", 0.0), (f"otm{int(args.otm * 100)}_stress", 0.05))
    for mode, slip in arms_to_run:
        rows = []
        for c in sel:
            snap = dt.date.fromisoformat(c["snapshot"])
            exp = dt.date.fromisoformat(c["expiration"])
            spot, _ = on_or_before(spy, snap)
            s_exp, exp_d = on_or_before(spy, exp)
            if spot is None or s_exp is None:
                continue
            p = pick_put(c["puts"], spot, "atm" if mode.startswith("atm") else "d30", otm=args.otm)
            if p is None:
                continue
            K = p["strike"]
            premium = max(p["bid"] - slip, 0.0) * 100
            payoff = max(0.0, K - s_exp) * 100
            collateral = K * 100
            rate, _ = on_or_before(tbill, snap, 10)
            days = (exp_d - snap).days
            interest = collateral * (rate or 0.0) / 360.0 * days
            net = premium - payoff - (COMMISSION + FEES) + interest
            pi0, _ = on_or_before(put_idx, snap)
            pi1, _ = on_or_before(put_idx, exp_d)
            tb_ret = (rate or 0.0) / 360.0 * days
            rows.append({"snapshot": c["snapshot"], "expiration": c["expiration"], "days": days, "spot": spot, "strike": K, "bid": p["bid"], "ask": p["ask"],
                         "iv": p["vol"], "delta": p["delta"], "premium": round(premium, 2), "payoff": round(payoff, 2), "interest": round(interest, 2),
                         "net": round(net, 2), "ret": round(net / collateral, 5), "tbill_ret": round(tb_ret, 5), "spy_ret": round(s_exp / spot - 1, 5),
                         "put_index_ret": (round(pi1 / pi0 - 1, 5) if pi0 and pi1 else None)})
        if len(rows) < 4:
            report["arms"][mode] = {"n": len(rows)}
            continue
        rets = [r["ret"] for r in rows]
        ex = [r["ret"] - r["tbill_ret"] for r in rows]
        spyx = [r["spy_ret"] - r["tbill_ret"] for r in rows]
        res = {"strategy": stats(rets, CYCLES_PER_YEAR), "spy_same_cycles": stats([r["spy_ret"] for r in rows], CYCLES_PER_YEAR),
               "sharpe_excess_strategy": round(statistics.fmean(ex) / statistics.stdev(ex) * math.sqrt(CYCLES_PER_YEAR), 3),
               "sharpe_excess_spy": round(statistics.fmean(spyx) / statistics.stdev(spyx) * math.sqrt(CYCLES_PER_YEAR), 3)}
        # equal-vol static mix of SPY and T-bills, weight set so its cycle vol equals the strategy's over the same rows
        w = statistics.stdev(rets) / statistics.stdev([r["spy_ret"] for r in rows])
        mix = [w * r["spy_ret"] + (1 - w) * r["tbill_ret"] for r in rows]
        mixx = [m_ - r["tbill_ret"] for m_, r in zip(mix, rows)]
        res["equal_vol_static_mix"] = {"weight_spy": round(w, 3), **stats(mix, CYCLES_PER_YEAR),
                                       "sharpe_excess": round(statistics.fmean(mixx) / statistics.stdev(mixx) * math.sqrt(CYCLES_PER_YEAR), 3)}
        pi = [(r["ret"], r["put_index_ret"]) for r in rows if r["put_index_ret"] is not None]
        if len(pi) > 3:
            a, b = zip(*pi)
            ma, mb = statistics.fmean(a), statistics.fmean(b)
            cov = sum((x - ma) * (y - mb) for x, y in pi) / (len(pi) - 1)
            corr = cov / (statistics.stdev(a) * statistics.stdev(b))
            mad = statistics.fmean(abs(x - y) for x, y in pi)
            res["validation_vs_PUT_index"] = {"n": len(pi), "corr": round(corr, 3), "mean_abs_diff_pp": round(mad * 100, 3),
                                              "mean_strategy_pct": round(ma * 100, 3), "mean_PUT_pct": round(mb * 100, 3),
                                              "pass": bool(corr >= 0.90 and mad * 100 <= 0.5)}
        res["by_year"] = {y: round(math.prod(1 + r["ret"] for r in rows if r["snapshot"].startswith(str(y))) - 1, 4) for y in sorted({int(r["snapshot"][:4]) for r in rows})}
        res["spy_by_year"] = {y: round(math.prod(1 + r["spy_ret"] for r in rows if r["snapshot"].startswith(str(y))) - 1, 4) for y in sorted({int(r["snapshot"][:4]) for r in rows})}
        res["worst_cycles"] = sorted(({"snapshot": r["snapshot"], "ret": r["ret"], "spy_ret": r["spy_ret"]} for r in rows), key=lambda x: x["ret"])[:5]
        report["arms"][mode] = res
        with (out / f"{mode}_cycles.csv").open("w", newline="") as fh:
            w_ = csv.DictWriter(fh, fieldnames=list(rows[0].keys()))
            w_.writeheader()
            w_.writerows(rows)
    (out / "manifest.json").write_text(json.dumps({"chains": args.chains, "chains_sha256": sha256(args.chains), "spy_sha256": sha256(args.spy),
                                                   "put_index_sha256": sha256(args.put_index), "commit": commit, "command": " ".join(sys.argv),
                                                   "generated_utc": stamp, "stage": [str(lo), str(hi)], "costs": {"commission": COMMISSION, "fees": FEES}}, indent=2))
    (out / "summary.json").write_text(json.dumps(report, indent=2, default=str))
    for mode, r in report["arms"].items():
        if "strategy" not in r:
            print(mode, r)
            continue
        s, p, m = r["strategy"], r["spy_same_cycles"], r["equal_vol_static_mix"]
        print(f"{mode}: n={s['n']} CAGR {s['cagr']:.2%} vol {s['ann_vol']:.1%} Sharpe(ex) {r['sharpe_excess_strategy']} DD {s['max_dd']:.1%} worst {s['worst']:.2%} | "
              f"SPY CAGR {p['cagr']:.2%} vol {p['ann_vol']:.1%} Sharpe(ex) {r['sharpe_excess_spy']} DD {p['max_dd']:.1%} | "
              f"eq-vol mix w={m['weight_spy']} CAGR {m['cagr']:.2%} Sharpe(ex) {m['sharpe_excess']} DD {m['max_dd']:.1%}")
        if "validation_vs_PUT_index" in r:
            print("   validation vs ^PUT:", r["validation_vs_PUT_index"])
        print("   by year:", r["by_year"], "| SPY:", r["spy_by_year"])
        print("   worst cycles:", r["worst_cycles"][:3])
    print("written:", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
