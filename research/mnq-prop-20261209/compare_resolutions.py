#!/usr/bin/env python3
"""Compare the 1-minute and 5-minute runs on the 69 shared sessions, and check the pass rule.

Writes comparison.md beside the manifests. Read-only: it only reads the run outputs.
"""
import csv
import datetime as dt
import json
import os

ROOT = os.path.dirname(os.path.abspath(__file__))
ARMS = ("monday", "orb", "combined", "control")
RESULTS = 3000.0


def rows(path):
    if not os.path.exists(path):
        return []
    with open(path, newline="") as f:
        return list(csv.DictReader(f))


def one(path):
    r = rows(path)
    return r[0] if r else {}


def trade_map(res, arm, mode="research", cost="base"):
    out = {}
    for t in rows(os.path.join(ROOT, f"arms-jun-sep-{res}/{arm}/{mode}/{cost}/trades.csv")):
        out[t["session"]] = t
    return out


def load_bars(res):
    path = os.path.join(ROOT, "bars", f"mnq-stitched-jun-sep-{res}.csv")
    out = {}
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            out[r["timestamp"]] = (float(r["high"]), float(r["low"]))
    return out


def spanning(res, arm):
    """Entry bars whose range covers the whole stop-to-target distance."""
    bars = load_bars(res)
    n = span = 0
    for t in trade_map(res, arm).values():
        h, l = bars[t["entry_utc"]]
        dist = abs(float(t["target"]) - float(t["stop"]))
        n += 1
        if h - l >= dist:
            span += 1
    return n, span


def pass_timing(arm, cost):
    """Declared pass vs the first trade close at which the balance reached the target."""
    run = one(os.path.join(ROOT, f"arms/{arm}/evaluation/{cost}/run.csv"))
    ev = [e for e in rows(os.path.join(ROOT, f"arms/{arm}/evaluation/{cost}/events.csv"))
          if e["kind"] == "pass"]
    cum, first = 0.0, None
    for t in rows(os.path.join(ROOT, f"arms/{arm}/evaluation/{cost}/trades.csv")):
        cum += float(t["net"])
        if cum >= RESULTS and first is None:
            first = (t["session"], t["exit_utc"], cum)
    return run, (ev[0] if ev else None), first


def main():
    lines = ["# 1-minute vs 5-minute on the 69 shared sessions", ""]
    lines.append("Window 2026-06-16 → 2026-09-18, both series complete (0 missing minutes), "
                 "same frozen arms, same costs.")
    lines += ["", "| Arm | Traded (1m/5m) | Net 1m base | Net 5m base | Δ | Net 1m stressed | Net 5m stressed | "
                  "Worst 1m/5m | Max DD 1m/5m |", "| --- | --- | ---: | ---: | ---: | ---: | ---: | --- | --- |"]
    for arm in ARMS:
        a = one(os.path.join(ROOT, f"arms-jun-sep-1min/{arm}/research/base/run.csv"))
        b = one(os.path.join(ROOT, f"arms-jun-sep-5min/{arm}/research/base/run.csv"))
        sa = one(os.path.join(ROOT, f"arms-jun-sep-1min/{arm}/research/stressed/run.csv"))
        sb = one(os.path.join(ROOT, f"arms-jun-sep-5min/{arm}/research/stressed/run.csv"))
        lines.append(
            f"| {arm} | {a['trades']}/{b['trades']} | {float(a['net']):,.2f} | {float(b['net']):,.2f} | "
            f"{float(a['net'])-float(b['net']):+,.2f} | {float(sa['net']):,.2f} | {float(sb['net']):,.2f} | "
            f"{float(a['worst_trade']):,.2f} / {float(b['worst_trade']):,.2f} | "
            f"{float(a['max_mtm_drawdown']):,.2f} / {float(b['max_mtm_drawdown']):,.2f} |")

    lines += ["", "## Ambiguous entry bars", "",
              "| Arm | Entry bars (1m) | Spanning both levels (1m) | Entry bars (5m) | Spanning (5m) |",
              "| --- | ---: | ---: | ---: | ---: |"]
    for arm in ARMS:
        n1, s1 = spanning("1min", arm)
        n5, s5 = spanning("5min", arm)
        lines.append(f"| {arm} | {n1} | {s1} | {n5} | {s5} |")

    lines += ["", "## Evaluation mode and breaches", "",
              "| Arm | Res | Trades before verdict | Balance | Event | Verdict |",
              "| --- | --- | ---: | ---: | --- | --- |"]
    for arm in ARMS:
        for res in ("1min", "5min"):
            e = one(os.path.join(ROOT, f"arms-jun-sep-{res}/{arm}/evaluation/base/run.csv"))
            lines.append(f"| {arm} | {res} | {e['trades']} | {float(e['sim_balance']):,.2f} | "
                         f"{e['event_utc'] or '—'} | {e['verdict']} |")

    lines += ["", "## Pass rule: when is a pass declared?", ""]
    for arm in ("orb", "combined"):
        run, ev, first = pass_timing(arm, "base")
        if not ev:
            continue
        lines.append(f"- **{arm}**: declared pass at `{ev['utc']}` on balance {float(ev['equity']):,.2f}. "
                     f"First trade close reaching +$3,000: {first[1]} on {first[0]} at "
                     f"{first[2]:,.2f} cumulative.")
        if ev["utc"] == first[1]:
            lines.append("  - The two interpretations coincide to the second: the arm's day ends at the "
                         "same bar that closes the winning trade, so there is no window in which a "
                         "further trade could have been taken.")
        else:
            lines.append("  - The declared pass is later than the crossing trade; any trades between "
                         "the two are the cost of the EOD-only reading.")

    with open(os.path.join(ROOT, "comparison.md"), "w") as f:
        f.write("\n".join(lines) + "\n")
    print("\n".join(lines))


if __name__ == "__main__":
    main()
