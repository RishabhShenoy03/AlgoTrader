#!/usr/bin/env python3
"""Experiment 8: diversified futures trend (Baz et al. triple EWMAC) and trend+carry, volatility
targeted, on Databento daily continuous front/second contracts. Pre-registered in
docs/research/2026-12-01/EDGE_SEARCH_PREREG_8_FUTURES_TREND_CARRY.md.

Fractional-contract accounting in notional terms is the research result; an integer-contract run
at --capital with the declared multipliers is reported alongside.
"""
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

SPANS = [(8, 24), (16, 48), (32, 96)]
TARGET_VOL, IDM, LEV_CAP, BUFFER = 0.15, 2.0, 4.0, 0.10
VOL_SPAN = 32
MONTHS = "FGHJKMNQUVXZ"
U1 = ["ES", "NQ", "ZN", "ZB", "6E", "6J", "CL", "GC", "HG", "ZC"]
U2 = ["RTY", "YM", "ZF", "6B", "6A", "NG", "SI", "ZS", "ZW", "LE"]
# multiplier (USD per 1.0 price point), tick value USD, per-side fee USD (micro where it exists)
SPECS = {
    "ES": (5, 1.25, 0.96), "NQ": (2, 0.50, 0.96), "RTY": (5, 0.50, 0.96), "YM": (0.5, 0.50, 0.96),
    "ZN": (1000, 15.625, 2.51), "ZB": (1000, 31.25, 2.51), "ZF": (1000, 7.8125, 2.51),
    "6E": (12500, 1.25, 0.96), "6J": (12_500_000, 6.25, 2.51), "6B": (6250, 0.625, 0.96), "6A": (10000, 1.00, 0.96),
    "CL": (100, 1.00, 0.96), "NG": (10000, 10.0, 2.51), "GC": (10, 1.00, 0.96), "HG": (2500, 1.25, 0.96),
    "SI": (1000, 5.00, 0.96), "ZC": (5000, 12.50, 2.51), "ZS": (5000, 12.50, 2.51), "ZW": (5000, 12.50, 2.51),
    "LE": (400, 10.0, 2.51),
}
STAGES = {"dev": (dt.date(2010, 7, 1), dt.date(2018, 12, 31)), "eval": (dt.date(2019, 1, 1), dt.date(2026, 6, 30))}


def sha256(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def expiry_from_raw(sym: str, around: dt.date):
    m = sym[-2] if sym[-1].isdigit() and not sym[-2].isdigit() else None
    if m is None or m not in MONTHS:
        # two-digit year form e.g. ESZ25
        m = sym[-3]
        yy = int(sym[-2:])
        year = 2000 + yy
    else:
        y = int(sym[-1])
        year = (around.year // 10) * 10 + y
        if year < around.year - 1:
            year += 10
    return year * 12 + (MONTHS.index(m) + 1)


def load_continuous(csv_path, map_path, gc_daily_csv):
    df = pd.read_csv(csv_path, parse_dates=["ts_event"])
    df["date"] = df["ts_event"].dt.date
    maps = json.load(open(map_path))
    rows = {}
    for alias, g in df.groupby("symbol"):
        root, _, rank = alias.split(".")
        iv = maps.get(alias, [])
        g = g.sort_values("date").set_index("date")
        raw = pd.Series(index=g.index, dtype=object)
        for x in iv:
            d0, d1 = dt.date.fromisoformat(x["d0"]), dt.date.fromisoformat(x["d1"])
            raw.loc[[d for d in g.index if d0 <= d < d1]] = x["s"]
        g = g.assign(raw=raw)
        rows.setdefault(root, {})[int(rank)] = g[["close", "instrument_id", "raw", "volume"]]
    # GC from the all-expiry daily file: build v0/v1 by volume ourselves
    gdf = pd.read_csv(gc_daily_csv, parse_dates=["ts_event"])
    gdf = gdf[gdf["symbol"].str.match(r"^GC[FGHJKMNQUVXZ]\d+$")]
    gdf["date"] = gdf["ts_event"].dt.date
    v0, v1 = [], []
    for d, g in gdf.groupby("date"):
        g = g.sort_values("volume", ascending=False)
        if len(g) >= 2:
            v0.append((d, g.iloc[0]["close"], g.iloc[0]["instrument_id"], g.iloc[0]["symbol"], g.iloc[0]["volume"]))
            v1.append((d, g.iloc[1]["close"], g.iloc[1]["instrument_id"], g.iloc[1]["symbol"], g.iloc[1]["volume"]))
    for rank, lst in ((0, v0), (1, v1)):
        f = pd.DataFrame(lst, columns=["date", "close", "instrument_id", "raw", "volume"]).set_index("date")
        rows.setdefault("GC", {})[rank] = f
    return rows


def build_market(root, parts):
    """Chained daily log returns on the front, carry series, price and roll count."""
    f0, f1 = parts[0], parts[1]
    idx = sorted(set(f0.index) & set(f1.index))
    f0, f1 = f0.loc[idx], f1.loc[idx]
    rets, carry, dropped = [], [], 0
    for i in range(1, len(idx)):
        d, p = idx[i], idx[i - 1]
        if f0.loc[d, "instrument_id"] == f0.loc[p, "instrument_id"]:
            r = math.log(f0.loc[d, "close"] / f0.loc[p, "close"])
        elif f0.loc[d, "instrument_id"] == f1.loc[p, "instrument_id"]:
            r = math.log(f0.loc[d, "close"] / f1.loc[p, "close"])
        else:
            r, dropped = 0.0, dropped + 1
        rets.append(r)
    ret = pd.Series(rets, index=idx[1:])
    for d in idx:
        try:
            e0 = expiry_from_raw(str(f0.loc[d, "raw"]), d)
            e1 = expiry_from_raw(str(f1.loc[d, "raw"]), d)
            months = e1 - e0
            if months <= 0 or months > 24:
                carry.append(np.nan)
                continue
            carry.append((f0.loc[d, "close"] - f1.loc[d, "close"]) / f1.loc[d, "close"] * 12.0 / months)
        except Exception:
            carry.append(np.nan)
    carry = pd.Series(carry, index=idx)
    # the second contract can be the nearer one for some products (v.1 by volume); carry sign then
    # flips. Use the expiry ordering: if second expires before front, negate.
    return {"ret": ret, "carry": carry, "price": f0["close"], "dropped_rolls": dropped, "raw0": f0["raw"]}


def trend_forecast(price: pd.Series):
    chg_std = price.diff().rolling(63).std()
    fs = []
    for s, l in SPANS:
        x = (price.ewm(span=s).mean() - price.ewm(span=l).mean()) / chg_std
        y = x / x.rolling(252).std()
        fs.append(y * np.exp(-(y ** 2) / 4) / 0.89)
    return pd.concat(fs, axis=1).mean(axis=1)


def run(markets, universe, forecast_fn, stage, capital, tick_mult, seed=None):
    lo, hi = STAGES[stage]
    dates = sorted(set().union(*[set(markets[m]["ret"].index) for m in universe]))
    dates = [d for d in dates if lo <= d <= hi]
    n = len(universe)
    pnl = pd.Series(0.0, index=dates)
    pos = {m: 0.0 for m in universe}
    gross_by_m, cost_total, trades = {m: 0.0 for m in universe}, 0.0, {m: 0 for m in universe}
    per_m_pnl = {m: pd.Series(0.0, index=dates) for m in universe}
    pnl_arr = np.zeros(len(dates))
    per_m_arr = {m: np.zeros(len(dates)) for m in universe}
    date_pos = {d: i for i, d in enumerate(dates)}
    for m in universe:
        mk = markets[m]
        price, ret = mk["price"], mk["ret"]
        vol = ret.ewm(span=VOL_SPAN).std() * math.sqrt(252)
        f = forecast_fn(m, mk)
        mult, tick_usd, fee = SPECS[m]
        # align everything to the stage dates once (plain arrays; the per-day loop is then cheap)
        common = [d for d in dates if d in ret.index and d in price.index]
        idxs = np.array([date_pos[d] for d in common])
        p_arr = price.reindex(common).to_numpy(dtype=float)
        r_arr = ret.reindex(common).to_numpy(dtype=float)
        v_arr = vol.reindex(common).to_numpy(dtype=float)
        f_arr = f.reindex(common).to_numpy(dtype=float)
        if seed is not None:
            signs = np.array([seed_sign(seed, m, d) for d in common])
            f_arr = np.abs(f_arr) * signs
        # Buffer (Carver): width = BUFFER x the position at a typical forecast magnitude (the
        # trailing mean |forecast|, no look-ahead), and trades go to the buffer EDGE, not to the
        # target. Sizing the buffer off the current target (run 1) collapsed it near zero forecasts.
        absf = pd.Series(np.abs(f_arr)).rolling(252, min_periods=60).mean().to_numpy()
        p = 0.0
        for k in range(len(common)):
            pr, r, sv, fv = p_arr[k], r_arr[k], v_arr[k], f_arr[k]
            if np.isfinite(pr) and np.isfinite(r):
                day = p * mult * pr * (math.exp(r) - 1)
                pnl_arr[idxs[k]] += day
                per_m_arr[m][idxs[k]] += day
            if not (np.isfinite(fv) and np.isfinite(sv) and sv > 0 and np.isfinite(pr) and np.isfinite(absf[k]) and absf[k] > 0):
                continue
            cap_ct = LEV_CAP * capital / (mult * pr) / n
            unit = capital * TARGET_VOL * IDM * (1.0 / n) / (sv * mult * pr)  # contracts per unit forecast
            target = max(min(unit * fv, cap_ct), -cap_ct)
            width = BUFFER * unit * absf[k]
            lo_e, hi_e = target - width, target + width
            new_p = p
            if p < lo_e:
                new_p = lo_e
            elif p > hi_e:
                new_p = hi_e
            if new_p != p:
                c = abs(new_p - p) * (fee + tick_mult * tick_usd)
                pnl_arr[idxs[k]] -= c
                cost_total += c
                trades[m] += 1
                p = new_p
        pos[m] = p
    pnl = pd.Series(pnl_arr, index=dates)
    per_m_pnl = {m: pd.Series(per_m_arr[m], index=dates) for m in universe}
    eq = capital + pnl.cumsum()
    daily = pnl / capital
    years = (dates[-1] - dates[0]).days / 365.25
    sharpe = daily.mean() / daily.std() * math.sqrt(252) if daily.std() > 0 else float("nan")
    peak, dd = -1e18, 0.0
    for v in eq:
        peak = max(peak, v)
        dd = max(dd, (peak - v) / capital)
    by_year = {y: round(float(pnl[[d.year == y for d in dates]].sum()) / capital, 4) for y in sorted({d.year for d in dates})}
    per_m = {m: round(float(per_m_pnl[m].mean() / per_m_pnl[m].std() * math.sqrt(252)), 2) if per_m_pnl[m].std() > 0 else None for m in universe}
    return {"sharpe": round(float(sharpe), 3), "ann_return": round(float(daily.mean() * 252), 4), "ann_vol": round(float(daily.std() * math.sqrt(252)), 4),
            "max_dd_pct_capital": round(dd, 4), "total_cost_pct_capital": round(cost_total / capital, 4),
            "round_trips_per_market_year": round(sum(trades.values()) / 2 / n / years, 2), "by_year": by_year, "per_market_gross_sharpe": per_m,
            "n_positive_markets": sum(1 for v in per_m.values() if v and v > 0)}, daily


def seed_sign(seed, m, d):
    rnd = random.Random(f"{seed}-{m}-{d.year}-{d.month}")
    return rnd.choice((1.0, -1.0))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--continuous-csv", required=True)
    ap.add_argument("--map", required=True)
    ap.add_argument("--gc-daily-csv", required=True)
    ap.add_argument("--stage", choices=STAGES, required=True)
    ap.add_argument("--capital", type=float, default=100_000)
    ap.add_argument("--seeds", type=int, default=200)
    ap.add_argument("--out", default="research/edge-search/runs")
    args = ap.parse_args()
    raw = load_continuous(args.continuous_csv, args.map, args.gc_daily_csv)
    markets = {root: build_market(root, parts) for root, parts in raw.items() if 0 in parts and 1 in parts}
    stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out = Path(args.out) / f"trend_carry_{args.stage}_{stamp}"
    out.mkdir(parents=True, exist_ok=False)
    try:
        commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    except Exception:
        commit = "unknown"
    tf = {m: trend_forecast(markets[m]["price"]) for m in markets}
    cf = {}
    for m in markets:
        c = markets[m]["carry"].ewm(span=90).mean()
        vol = markets[m]["ret"].ewm(span=VOL_SPAN).std() * math.sqrt(252)
        cfm = (c / vol)
        cfm = cfm / cfm.rolling(252).std()
        cf[m] = cfm.clip(-2, 2)
    tf_std = {m: tf[m] / tf[m].rolling(252).std() for m in markets}

    report = {"stage": args.stage, "dropped_roll_days": {m: markets[m]["dropped_rolls"] for m in markets}}
    for uname, uni in (("U1", U1), ("U2", U2)):
        uni = [m for m in uni if m in markets]
        res = {}
        for tick_mult, label in ((1.0, "1x"), (3.0, "3x")):
            res[f"T1_trend_{label}"], d_t1 = run(markets, uni, lambda m, mk: tf[m], args.stage, args.capital, tick_mult)
            res[f"TC1_trend_carry_{label}"], _ = run(markets, uni, lambda m, mk: 0.5 * tf_std[m] + 0.5 * cf[m], args.stage, args.capital, tick_mult)
            if label == "1x":
                res["control_long_only_volscaled"], _ = run(markets, uni, lambda m, mk: pd.Series(1.0, index=mk["price"].index), args.stage, args.capital, 1.0)
                res["control_TSH_expanding_mean_sign"], _ = run(markets, uni, lambda m, mk: np.sign(mk["ret"].expanding().mean()).reindex(mk["price"].index), args.stage, args.capital, 1.0)
                rs = []
                for s in range(args.seeds):
                    r_, _ = run(markets, uni, lambda m, mk: tf[m], args.stage, args.capital, 1.0, seed=s)
                    rs.append(r_["sharpe"])
                rs.sort()
                res["control_random_sign"] = {"seeds": args.seeds, "p10": rs[int(0.1 * len(rs))], "p50": rs[len(rs) // 2], "p90": rs[int(0.9 * len(rs))],
                                              "T1_percentile": round(sum(1 for x in rs if x < res["T1_trend_1x"]["sharpe"]) / len(rs), 3)}
                d_t1.to_csv(out / f"{uname}_T1_daily_returns.csv", header=["ret"])
        report[uname] = res
    (out / "manifest.json").write_text(json.dumps({"continuous_csv": args.continuous_csv, "sha256": sha256(args.continuous_csv),
                                                   "gc_daily_csv": args.gc_daily_csv, "gc_sha256": sha256(args.gc_daily_csv), "map": args.map,
                                                   "commit": commit, "command": " ".join(sys.argv), "generated_utc": stamp,
                                                   "params": {"spans": SPANS, "target_vol": TARGET_VOL, "idm": IDM, "lev_cap": LEV_CAP, "buffer": BUFFER,
                                                              "vol_span": VOL_SPAN, "capital": args.capital}, "U1": U1, "U2": U2, "specs": SPECS}, indent=2))
    (out / "summary.json").write_text(json.dumps(report, indent=2, default=str))
    for uname in ("U1", "U2"):
        r = report[uname]
        print(f"== {args.stage} {uname} ==")
        for k in ("T1_trend_1x", "T1_trend_3x", "TC1_trend_carry_1x", "TC1_trend_carry_3x", "control_long_only_volscaled", "control_TSH_expanding_mean_sign"):
            v = r[k]
            print(f"  {k:<32} Sharpe {v['sharpe']:>6}  ret {v['ann_return']:>7.2%}  vol {v['ann_vol']:>6.2%}  DD {v['max_dd_pct_capital']:>6.2%}  cost {v['total_cost_pct_capital']:>6.2%}  RT/mkt/yr {v['round_trips_per_market_year']}  +mkts {v['n_positive_markets']}")
        print("  random-sign:", r["control_random_sign"])
        print("  T1 by year:", r["T1_trend_1x"]["by_year"])
        print("  T1 per-market gross Sharpe:", r["T1_trend_1x"]["per_market_gross_sharpe"])
    print("written:", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
