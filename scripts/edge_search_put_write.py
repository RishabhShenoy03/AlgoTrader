#!/usr/bin/env python3
"""Experiment 12: cash-secured monthly SPY put-writing (PUT-index methodology) on DoltHub chains,
validated against the Cboe PUT index. Pre-registered in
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
STAGES = {"dev": (dt.date(2019, 3, 1), dt.date(2022, 12, 31)), "eval": (dt.date(2023, 1, 1), dt.date(2026, 6, 30))}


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


def nearest_on_or_before(series, d, back=6):
    for k in range(back + 1):
        v = series.get(d - dt.timedelta(days=k))
        if v is not None:
            return v, d - dt.timedelta(days=k)
    return None, None


def pick_put(puts, spot, mode):
    valid = [p for p in puts if p["bid"] > 0 and p["ask"] >= p["bid"]]
    if not valid:
        return None
    if mode == "atm":
        below = [p for p in valid if p["strike"] <= spot]
        return max(below, key=lambda p: p["strike"]) if below else min(valid, key=lambda p: abs(p["strike"] - spot))
    return min(valid, key=lambda p: abs(p["delta"] + 0.30))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--chains", required=True)
    ap.add_argument("--spy", required=True)
    ap.add_argument("--tbill", required=True)
    ap.add_argument("--put-index", required=True)
    ap.add_argument("--stage", choices=list(STAGES) + ["all"], required=True)
    ap.add_argument("--out", default="research/edge-search/runs")
    args = ap.parse_args()
    chains = json.loads(Path(args.chains).read_text())["expiries"]
    spy = load_daily(args.spy)
    tbill = load_tbill(args.tbill)
    put_idx = load_daily(args.put_index)
    lo, hi = (dt.date(2019, 3, 1), dt.date(2026, 6, 30)) if args.stage == "all" else STAGES[args.stage]
    stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out = Path(args.out) / f"put_write_{args.stage}_{stamp}"
    out.mkdir(parents=True, exist_ok=False)
    try:
        commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    except Exception:
        commit = "unknown"
    report = {"stage": args.stage, "arms": {}}
    keys = sorted(k for k in chains if lo <= dt.date.fromisoformat(k) <= hi and chains[k].get("puts"))
    for mode, slip in (("atm", 0.0), ("atm_stress", 0.05), ("d30", 0.0)):
        rows = []
        for k in keys:
            rec = chains[k]
            snap = dt.date.fromisoformat(rec["snapshot"])
            exp = dt.date.fromisoformat(rec["expiration_used"])
            spot, _ = nearest_on_or_before(spy, snap)
            s_exp, exp_d = nearest_on_or_before(spy, exp)
            if spot is None or s_exp is None:
                continue
            p = pick_put(rec["puts"], spot, "atm" if mode.startswith("atm") else "d30")
            if p is None:
                continue
            K = p["strike"]
            premium = max(p["bid"] - slip, 0.0) * 100
            payoff = max(0.0, K - s_exp) * 100
            collateral = K * 100
            # T-bill accrual on collateral between snapshot and expiry
            rate, _ = nearest_on_or_before(tbill, snap, 10)
            days = (exp_d - snap).days
            interest = collateral * (rate or 0.0) / 360.0 * days
            net = premium - payoff - (COMMISSION + FEES) + interest
            # SPY total return over the same span (price only; dividends small over a month, noted)
            spy_ret = s_exp / spot - 1
            pi0, _ = nearest_on_or_before(put_idx, snap)
            pi1, _ = nearest_on_or_before(put_idx, exp_d)
            rows.append({"expiry_sold": k, "snapshot": rec["snapshot"], "expiration": rec["expiration_used"], "spot": spot, "strike": K,
                         "bid": p["bid"], "ask": p["ask"], "iv": p["vol"], "delta": p["delta"], "premium": round(premium, 2), "payoff": round(payoff, 2),
                         "interest": round(interest, 2), "net": round(net, 2), "ret_on_collateral": round(net / collateral, 5),
                         "spy_ret": round(spy_ret, 5), "put_index_ret": (round(pi1 / pi0 - 1, 5) if pi0 and pi1 else None), "days": days})
        rets = [r["ret_on_collateral"] for r in rows]
        spyr = [r["spy_ret"] for r in rows]
        n = len(rets)
        if n < 3:
            report["arms"][mode] = {"n": n}
            continue
        periods_per_year = 12
        def stats(xs):
            m, sd = statistics.fmean(xs), statistics.stdev(xs)
            eq, peak, dd = 1.0, 1.0, 0.0
            for x in xs:
                eq *= 1 + x
                peak = max(peak, eq)
                dd = max(dd, 1 - eq / peak)
            years = n / periods_per_year
            return {"cagr": round(eq ** (1 / years) - 1, 4), "ann_vol": round(sd * math.sqrt(periods_per_year), 4),
                    "sharpe_vs_zero": round(m / sd * math.sqrt(periods_per_year), 3), "max_dd": round(dd, 4), "worst_month": round(min(xs), 4)}
        res = {"n": n, "strategy": stats(rets), "spy_same_months": stats(spyr)}
        # excess-over-T-bill Sharpe: subtract the interest component (already in net) -> use strategy ret minus tbill accrual ratio
        pi = [(r["ret_on_collateral"], r["put_index_ret"]) for r in rows if r["put_index_ret"] is not None]
        if len(pi) > 3 and mode == "atm":
            a, b = zip(*pi)
            ma, mb = statistics.fmean(a), statistics.fmean(b)
            cov = sum((x - ma) * (y - mb) for x, y in pi) / (len(pi) - 1)
            corr = cov / (statistics.stdev(a) * statistics.stdev(b))
            mad = statistics.fmean(abs(x - y) for x, y in pi)
            res["validation_vs_PUT_index"] = {"n": len(pi), "corr": round(corr, 3), "mean_abs_diff_pp": round(mad * 100, 3),
                                              "mean_strategy_pct": round(ma * 100, 3), "mean_PUT_pct": round(mb * 100, 3),
                                              "pass": bool(corr >= 0.90 and mad * 100 <= 0.5)}
        res["by_year"] = {y: round(math.prod(1 + r["ret_on_collateral"] for r in rows if r["expiry_sold"].startswith(str(y))) - 1, 4) for y in sorted({int(r["expiry_sold"][:4]) for r in rows})}
        res["spy_by_year"] = {y: round(math.prod(1 + r["spy_ret"] for r in rows if r["expiry_sold"].startswith(str(y))) - 1, 4) for y in sorted({int(r["expiry_sold"][:4]) for r in rows})}
        report["arms"][mode] = res
        with (out / f"{mode}_trades.csv").open("w", newline="") as fh:
            w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()))
            w.writeheader()
            w.writerows(rows)
    (out / "manifest.json").write_text(json.dumps({"chains": args.chains, "chains_sha256": sha256(args.chains), "spy_sha256": sha256(args.spy),
                                                   "put_index_sha256": sha256(args.put_index), "commit": commit, "command": " ".join(sys.argv),
                                                   "generated_utc": stamp, "stage": [str(lo), str(hi)], "costs": {"commission": COMMISSION, "fees": FEES}}, indent=2))
    (out / "summary.json").write_text(json.dumps(report, indent=2, default=str))
    print(json.dumps(report, indent=1, default=str)[:4000])
    print("written:", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
