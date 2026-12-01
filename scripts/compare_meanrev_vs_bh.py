#!/usr/bin/env python3
"""Compare the experiment-6 SPY mean-reversion equity curve against SPY buy-and-hold (dividends
reinvested), cash (13-week T-bill) and a static exposure-matched SPY/cash mix, over the full
period, each stage, each calendar year, rolling 3- and 5-year windows and the bear regimes.
Reads the committed run directories; writes a markdown report next to them."""
from __future__ import annotations

import argparse
import csv
import datetime as dt
import math
import statistics
from pathlib import Path

NOTIONAL = 50_000.0


def load_prices(path):
    rows = []
    with open(path) as fh:
        for r in csv.DictReader(fh):
            rows.append((dt.date.fromisoformat(r["date"][:10]), float(r["open"]), float(r["close"])))
    rows.sort()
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


def load_equity(run_dirs):
    """Chain stage curves additively: each run starts at NOTIONAL, and the rule sizes a fixed $50k
    per entry (P&L does not compound), so the next stage continues from the previous end value."""
    eq, offset = {}, 0.0
    for d in run_dirs:
        rows = []
        with open(Path(d) / "equity_base.csv") as fh:
            for r in csv.DictReader(fh):
                rows.append((dt.date.fromisoformat(r["date"]), float(r["equity_ex_interest"]), r["long"] == "1"))
        rows.sort()
        for date, e, is_long in rows:
            eq[date] = (e + offset, is_long)
        offset = rows[-1][1] + offset - NOTIONAL
    return dict(sorted(eq.items()))


def series_metrics(dates, values, tbill, label):
    """CAGR, annualised vol, Sharpe (excess over T-bill), max drawdown, final multiple."""
    rets, ex = [], []
    last_rate = 0.0
    for i in range(1, len(values)):
        r = values[i] / values[i - 1] - 1.0
        last_rate = tbill.get(dates[i - 1], last_rate)
        days = (dates[i] - dates[i - 1]).days
        rets.append(r)
        ex.append(r - last_rate / 360.0 * days)
    years = (dates[-1] - dates[0]).days / 365.25
    cagr = (values[-1] / values[0]) ** (1 / years) - 1 if years > 0 else float("nan")
    vol = statistics.stdev(rets) * math.sqrt(252) if len(rets) > 2 else float("nan")
    sharpe = (statistics.fmean(ex) * 252) / vol if vol and vol > 0 else float("nan")
    peak, dd = -1e18, 0.0
    for v in values:
        peak = max(peak, v)
        dd = max(dd, 1 - v / peak)
    return {"label": label, "start": dates[0], "end": dates[-1], "multiple": values[-1] / values[0], "cagr": cagr,
            "vol": vol, "sharpe": sharpe, "max_dd": dd}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--prices", required=True)
    ap.add_argument("--dividends", required=True)
    ap.add_argument("--tbill", required=True)
    ap.add_argument("--runs", nargs="+", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    px = load_prices(args.prices)
    divs = load_divs(args.dividends)
    tbill = load_tbill(args.tbill)
    strat_raw = load_equity(args.runs)
    dates = [d for d in strat_raw]
    pxd = {d: (o, c) for d, o, c in px}
    dates = [d for d in dates if d in pxd]

    # Strategy equity including T-bill interest on the whole notional while flat (same convention as the run).
    strat, acc, last_rate = [], 0.0, 0.0
    for i, d in enumerate(dates):
        eq, is_long = strat_raw[d]
        strat.append(eq + acc)
        if not is_long and i + 1 < len(dates):
            last_rate = tbill.get(d, last_rate)
            acc += NOTIONAL * last_rate / 360.0 * (dates[i + 1] - d).days
    # Buy and hold with dividends reinvested at the next open; cash; static mix.
    sh = NOTIONAL / pxd[dates[0]][0]
    bh, pending_div = [], 0.0
    for d in dates:
        if pending_div:
            sh += pending_div / pxd[d][0]
            pending_div = 0.0
        if d in divs and d != dates[0]:
            pending_div = divs[d] * sh
        bh.append(sh * pxd[d][1])
    cash, c, last_rate = [], NOTIONAL, 0.0
    for i, d in enumerate(dates):
        cash.append(c)
        if i + 1 < len(dates):
            last_rate = tbill.get(d, last_rate)
            c *= 1 + last_rate / 360.0 * (dates[i + 1] - d).days
    exposure = sum(1 for d in dates if strat_raw[d][1]) / len(dates)
    mix = [NOTIONAL * (exposure * b / bh[0] + (1 - exposure) * k / cash[0]) for b, k in zip(bh, cash)]  # rebalanced daily, cost free

    def window(d0, d1):
        idx = [i for i, d in enumerate(dates) if d0 <= d <= d1]
        if len(idx) < 30:
            return None
        sub = lambda s: [s[i] for i in idx]  # noqa: E731
        ds = sub(dates)
        return {k: series_metrics(ds, sub(v), tbill, k) for k, v in (("strategy", strat), ("buy_and_hold", bh), ("cash", cash), ("static_mix", mix))}

    lines = ["# Experiment 6 versus just holding SPY", "",
             f"Period {dates[0]} to {dates[-1]}; $50,000 start; strategy includes T-bill interest while flat; buy-and-hold reinvests dividends; "
             f"static mix = {exposure:.1%} SPY / {1 - exposure:.1%} T-bills rebalanced daily without cost (the strategy's average exposure).", ""]

    def table(title, w):
        out = [f"## {title}", "", "| Series | Multiple | CAGR | Ann. vol | Sharpe | Max DD |", "| --- | ---: | ---: | ---: | ---: | ---: |"]
        for k in ("strategy", "buy_and_hold", "static_mix", "cash"):
            m = w[k]
            out.append(f"| {k} | {m['multiple']:.2f}x | {m['cagr']:.2%} | {m['vol']:.1%} | {m['sharpe']:.2f} | {m['max_dd']:.1%} |")
        return out + [""]

    lines += table("Full period", window(dates[0], dates[-1]))
    lines += table("Development 1995 to 2012", window(dt.date(1995, 1, 1), dt.date(2012, 12, 31)))
    lines += table("Evaluation 2013 to 2026-06", window(dt.date(2013, 1, 1), dt.date(2026, 6, 30)))
    for title, a, b in (("Dot-com bear 2000-03 to 2002-10", dt.date(2000, 3, 24), dt.date(2002, 10, 9)),
                        ("GFC 2007-10 to 2009-03", dt.date(2007, 10, 9), dt.date(2009, 3, 9)),
                        ("2009-03 to 2019-12 bull", dt.date(2009, 3, 10), dt.date(2019, 12, 31)),
                        ("Covid 2020-02 to 2020-08", dt.date(2020, 2, 19), dt.date(2020, 8, 18)),
                        ("2022 bear 2022-01 to 2022-10", dt.date(2022, 1, 3), dt.date(2022, 10, 12)),
                        ("2023-01 to 2026-06", dt.date(2023, 1, 3), dt.date(2026, 6, 30))):
        w = window(a, b)
        if w:
            lines += table(title, w)

    # calendar years
    lines += ["## Calendar years (total return)", "", "| Year | Strategy | Buy and hold | Cash | Strategy beat B&H | Strategy beat cash |", "| --- | ---: | ---: | ---: | :-: | :-: |"]
    beat_bh = beat_cash = n = 0
    for y in range(dates[0].year, dates[-1].year + 1):
        w = window(dt.date(y, 1, 1), dt.date(y, 12, 31))
        if not w:
            continue
        s, b, k = w["strategy"]["multiple"] - 1, w["buy_and_hold"]["multiple"] - 1, w["cash"]["multiple"] - 1
        n += 1
        beat_bh += s > b
        beat_cash += s > k
        lines.append(f"| {y} | {s:+.1%} | {b:+.1%} | {k:+.1%} | {'yes' if s > b else 'no'} | {'yes' if s > k else 'no'} |")
    lines += ["", f"Strategy beat buy-and-hold in {beat_bh} of {n} years and beat cash in {beat_cash} of {n}.", ""]

    # rolling windows
    for years in (3, 5):
        wins_bh = wins_cash = wins_mix = tot = 0
        worst_gap = 1e9
        i = 0
        while i < len(dates):
            d0 = dates[i]
            d1 = d0.replace(year=d0.year + years) if d0.month != 2 or d0.day != 29 else d0.replace(year=d0.year + years, day=28)
            if d1 > dates[-1]:
                break
            w = window(d0, d1)
            if w:
                tot += 1
                s, b, k, m = (w[x]["cagr"] for x in ("strategy", "buy_and_hold", "cash", "static_mix"))
                wins_bh += s > b
                wins_cash += s > k
                wins_mix += s > m
                worst_gap = min(worst_gap, s - b)
            i += 21  # monthly steps
        lines += [f"## Rolling {years}-year windows (monthly steps, {tot} windows)", "",
                  f"- Strategy CAGR beat buy-and-hold in {wins_bh / tot:.0%} of windows; beat cash in {wins_cash / tot:.0%}; beat the exposure-matched static mix in {wins_mix / tot:.0%}.",
                  f"- Worst CAGR shortfall versus buy-and-hold in any window: {worst_gap:+.1%} per year.", ""]
    Path(args.out).write_text("\n".join(lines))
    print("\n".join(lines))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
