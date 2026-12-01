#!/usr/bin/env python3
"""Experiment 6: daily SPY Bollinger mean reversion, pre-registered in
docs/research/2026-12-01/EDGE_SEARCH_PREREG_6_SPY_MEANREV.md.

Buy next open after a close below mean-2SD(20); sell next open after a close above mean(20).
$50k per entry, whole shares, IBKR Fixed costs, dividends credited, T-bill on idle cash.
"""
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

NOTIONAL = 50_000.0
LOOKBACK, K = 20, 2.0
COSTS = {"base": {"slip": 0.005}, "stress": {"slip": 0.02}}
SEC_FEE = 0.0000278
STAGES = {"dev": (dt.date(1995, 1, 3), dt.date(2012, 12, 31)), "eval": (dt.date(2013, 1, 1), dt.date(2026, 6, 30))}


def sha256(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()


def load_bars(path: Path):
    rows = []
    with path.open() as fh:
        for r in csv.DictReader(fh):
            rows.append({"date": dt.date.fromisoformat(r["date"][:10]), "o": float(r["open"]), "c": float(r["close"])})
    rows.sort(key=lambda x: x["date"])
    return rows


def load_divs(path: Path | None):
    out = {}
    if path and path.exists():
        with path.open() as fh:
            for r in csv.DictReader(fh):
                out[dt.date.fromisoformat(r["ex_date"])] = float(r["amount"])
    return out


def load_tbill(path: Path | None):
    out = {}
    if path and path.exists():
        for line in path.read_text().splitlines()[1:]:
            d, v = line.split(",")[:2]
            try:
                out[dt.date.fromisoformat(d)] = float(v) / 100.0
            except ValueError:
                continue
    return out


def side_cost(price, shares, slip, sell):
    commission = min(max(0.005 * shares, 1.00), 0.01 * price * shares)
    return commission + slip * shares + (SEC_FEE * price * shares if sell else 0.0)


def summarize(vals):
    n = len(vals)
    if n < 2:
        return {"n": n, "sum": round(sum(vals), 2) if vals else 0}
    m, sd = statistics.fmean(vals), statistics.stdev(vals)
    top5 = sum(sorted(vals, reverse=True)[:5])
    return {"n": n, "sum": round(sum(vals), 2), "mean": round(m, 2), "sd": round(sd, 2),
            "t": round(m / (sd / math.sqrt(n)), 2) if sd > 0 else None,
            "win_rate": round(sum(1 for x in vals if x > 0) / n, 3), "sum_without_top5": round(sum(vals) - top5, 2)}


def simulate(bars, idx_lo, idx_hi, divs, tbill, slip, entry_days=None):
    """Run the rule between bar indices [idx_lo, idx_hi]. If entry_days (set of indices) is given,
    entries happen on those signal days instead of the Bollinger trigger (random-entry control)."""
    trades, equity_curve = [], []
    long_, shares, entry_px, entry_i = False, 0, 0.0, -1
    cash = NOTIONAL
    cash_interest = 0.0
    last_rate = 0.0
    for i in range(idx_lo, idx_hi + 1):
        b = bars[i]
        # fills at today's open from yesterday's signal
        if i > idx_lo and pending == "buy":
            shares = int(NOTIONAL // bars[i - 1]["c"])
            entry_px = b["o"]
            cost = side_cost(entry_px, shares, slip, False)
            cash -= shares * entry_px + cost
            long_, entry_i = True, i
            trade = {"entry_date": b["date"], "entry": entry_px, "shares": shares, "entry_cost": round(cost, 2), "divs": 0.0}
        elif i > idx_lo and pending == "sell":
            exit_px = b["o"]
            cost = side_cost(exit_px, shares, slip, True)
            cash += shares * exit_px - cost
            trade.update({"exit_date": b["date"], "exit": exit_px, "exit_cost": round(cost, 2), "hold_days": i - entry_i,
                          "gross": round((exit_px - trade["entry"]) * shares, 2)})
            trade["net"] = round(trade["gross"] - trade["entry_cost"] - cost + trade["divs"], 2)
            trades.append(trade)
            long_, shares = False, 0
        pending = None
        # dividends: held at the prior close if long and ex-date is today
        if long_ and b["date"] in divs and i > entry_i:
            trade["divs"] += divs[b["date"]] * shares
            cash += divs[b["date"]] * shares
        # idle cash interest (calendar days to next bar)
        if not long_ and tbill:
            last_rate = tbill.get(b["date"], last_rate)
            days = (bars[i + 1]["date"] - b["date"]).days if i + 1 < len(bars) else 1
            cash_interest += NOTIONAL * last_rate / 360.0 * days
        # signal on today's close
        if i >= LOOKBACK - 1:
            window = [bars[j]["c"] for j in range(i - LOOKBACK + 1, i + 1)]
            mean = statistics.fmean(window)
            sd = math.sqrt(sum((x - mean) ** 2 for x in window) / LOOKBACK)
            if not long_:
                trigger = (i in entry_days) if entry_days is not None else (b["c"] < mean - K * sd)
                if trigger and i + 1 <= idx_hi:
                    pending = "buy"
            elif b["c"] > mean and i + 1 <= idx_hi:
                pending = "sell"
        equity_curve.append((b["date"], cash + (shares * b["c"] if long_ else 0.0), long_))
    # force-close an open position at the last bar's close for accounting (flagged)
    forced = None
    if long_:
        exit_px = bars[idx_hi]["c"]
        cost = side_cost(exit_px, shares, slip, True)
        trade.update({"exit_date": bars[idx_hi]["date"], "exit": exit_px, "exit_cost": round(cost, 2), "hold_days": idx_hi - entry_i,
                      "gross": round((exit_px - trade["entry"]) * shares, 2), "forced_close": True})
        trade["net"] = round(trade["gross"] - trade["entry_cost"] - cost + trade["divs"], 2)
        trades.append(trade)
        forced = trade["net"]
    return trades, equity_curve, cash_interest, forced


def max_drawdown(curve):
    peak, dd = -1e18, 0.0
    for _, eq, _ in curve:
        peak = max(peak, eq)
        dd = max(dd, (peak - eq) / peak if peak > 0 else 0.0)
    return dd


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", required=True)
    ap.add_argument("--dividends")
    ap.add_argument("--tbill")
    ap.add_argument("--stage", choices=STAGES, required=True)
    ap.add_argument("--seeds", type=int, default=500)
    ap.add_argument("--out", default="research/edge-search/runs")
    ap.add_argument("--lookback", type=int, default=20, help="POST-HOC sensitivity only; the registered rule is 20")
    ap.add_argument("--k", type=float, default=2.0, help="POST-HOC sensitivity only; the registered rule is 2.0")
    args = ap.parse_args()
    global LOOKBACK, K
    LOOKBACK, K = args.lookback, args.k
    bars = load_bars(Path(args.data))
    divs = load_divs(Path(args.dividends) if args.dividends else None)
    tbill = load_tbill(Path(args.tbill) if args.tbill else None)
    lo, hi = STAGES[args.stage]
    idx = [i for i, b in enumerate(bars) if lo <= b["date"] <= hi]
    i0, i1 = idx[0], idx[-1]
    stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out = Path(args.out) / f"meanrev_SPY_{args.stage}_{stamp}"
    out.mkdir(parents=True, exist_ok=False)
    try:
        commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    except Exception:
        commit = "unknown"

    report = {"stage": args.stage, "first": str(bars[i0]["date"]), "last": str(bars[i1]["date"]), "sessions": len(idx),
              "tbill_available": bool(tbill), "dividends_loaded": len(divs)}
    years = (bars[i1]["date"] - bars[i0]["date"]).days / 365.25
    # buy and hold total return on NOTIONAL
    sh_bh = NOTIONAL / bars[i0]["o"]
    div_bh = sum(a * sh_bh for d, a in divs.items() if bars[i0]["date"] < d <= bars[i1]["date"])
    bh_end = sh_bh * bars[i1]["c"] + div_bh
    report["buy_and_hold"] = {"end_value": round(bh_end, 2), "pnl": round(bh_end - NOTIONAL, 2), "cagr": round((bh_end / NOTIONAL) ** (1 / years) - 1, 4)}
    for cname, cost in COSTS.items():
        trades, curve, cash_int, forced = simulate(bars, i0, i1, divs, tbill, cost["slip"])
        nets = [t["net"] for t in trades]
        s = summarize(nets)
        exposure = sum(1 for _, _, l in curve if l) / len(curve)
        end_eq = curve[-1][1]
        res = {**s, "exposure": round(exposure, 3), "forced_close_net": forced,
               "longest_hold_days": max((t["hold_days"] for t in trades), default=0),
               "worst_trade": round(min(nets), 2) if nets else None,
               "dividends_received": round(sum(t["divs"] for t in trades), 2),
               "cash_interest_when_flat": round(cash_int, 2),
               "end_equity_ex_interest": round(end_eq, 2), "end_equity_with_interest": round(end_eq + cash_int, 2),
               "cagr_ex_interest": round((end_eq / NOTIONAL) ** (1 / years) - 1, 4),
               "cagr_with_interest": round(((end_eq + cash_int) / NOTIONAL) ** (1 / years) - 1, 4),
               "max_drawdown_mtm": round(max_drawdown(curve), 4),
               "exposure_scaled_bh_pnl": round((bh_end - NOTIONAL) * exposure, 2),
               "by_year": {y: round(sum(t["net"] for t in trades if t["exit_date"].year == y), 2) for y in sorted({t["exit_date"].year for t in trades})}}
        report[cname] = res
        if cname == "base":
            with (out / "trades_base.csv").open("w", newline="") as fh:
                keys = ["entry_date", "exit_date", "shares", "entry", "exit", "hold_days", "gross", "divs", "entry_cost", "exit_cost", "net", "forced_close"]
                w = csv.DictWriter(fh, fieldnames=keys, extrasaction="ignore")
                w.writeheader()
                w.writerows(trades)
            with (out / "equity_base.csv").open("w", newline="") as fh:
                w = csv.writer(fh)
                w.writerow(["date", "equity_ex_interest", "long"])
                w.writerows([(d, round(e, 2), int(l)) for d, e, l in curve])
            # random-entry control: same number of entries, random signal days, same exit rule
            rng = random.Random(20261201)
            n_entries = len(trades)
            candidates = list(range(i0 + LOOKBACK - 1, i1))
            totals = []
            for _ in range(args.seeds):
                days = set(rng.sample(candidates, min(n_entries * 3, len(candidates))))  # oversample; only flat days trigger
                tr, _, _, _ = simulate(bars, i0, i1, divs, tbill, cost["slip"], entry_days=days)
                # keep the first n_entries trades so trade count matches
                totals.append(sum(t["net"] for t in tr[:n_entries]))
            totals.sort()
            actual = s.get("sum", 0.0)
            report["random_entry_control"] = {"seeds": args.seeds, "entries_matched": n_entries,
                                              "p5": round(totals[int(0.05 * len(totals))], 2), "p50": round(totals[len(totals) // 2], 2),
                                              "p95": round(totals[int(0.95 * len(totals))], 2), "actual": actual,
                                              "actual_percentile": round(sum(1 for x in totals if x < actual) / len(totals), 3)}
    (out / "manifest.json").write_text(json.dumps({"data": args.data, "data_sha256": sha256(Path(args.data)),
                                                   "dividends": args.dividends, "tbill": args.tbill, "commit": commit,
                                                   "command": " ".join(sys.argv), "generated_utc": stamp, "stage_dates": [str(lo), str(hi)],
                                                   "notional": NOTIONAL, "lookback": LOOKBACK, "k": K, "costs": COSTS}, indent=2))
    (out / "summary.json").write_text(json.dumps(report, indent=2, default=str))
    b = report["base"]
    print(f"{args.stage}: trades {b['n']}, net {b['sum']} (mean {b.get('mean')}, t {b.get('t')}, win {b.get('win_rate')}), "
          f"w/o top5 {b.get('sum_without_top5')}, exposure {b['exposure']}, maxDD {b['max_drawdown_mtm']}, "
          f"CAGR {b['cagr_ex_interest']} (with T-bill {b['cagr_with_interest']}) vs B&H CAGR {report['buy_and_hold']['cagr']} pnl {report['buy_and_hold']['pnl']}; "
          f"exposure-scaled B&H {b['exposure_scaled_bh_pnl']}; stress net {report['stress']['sum']}")
    print("random-entry control:", report["random_entry_control"])
    print("by year:", b["by_year"])
    print("written:", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
