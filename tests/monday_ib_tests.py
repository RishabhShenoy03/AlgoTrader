#!/usr/bin/env python3
"""Deterministic tests for the Monday-long / initial-balance backend and the prop-rule port.
Synthetic 1-minute sessions are built by hand; every assertion is arithmetic. No network, no
broker."""
from __future__ import annotations

import datetime as dt
import sys
from pathlib import Path
from zoneinfo import ZoneInfo

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "scripts"))
import monday_ib_backtest as mb  # noqa: E402

ET = ZoneInfo("America/New_York")
UTC = dt.timezone.utc
checks = failures = 0


def check(ok, what):
    global checks, failures
    checks += 1
    if not ok:
        failures += 1
        print("FAILED:", what)


def session(date, path, start=mb.RTH_OPEN, end=16 * 60):
    """path(m) -> (o,h,l,c) for minute-of-day m (ET)."""
    s = {}
    for m in range(start, end):
        o, h, l, c = path(m)
        ts = dt.datetime(date.year, date.month, date.day, m // 60, m % 60, tzinfo=ET).astimezone(UTC)
        s[m] = mb.Bar(ts, o, h, l, c)
    return s


flat = lambda m: (100.0, 100.5, 99.5, 100.0)   # noqa: E731  previous-session path: RTH range 1.0
quiet = lambda m: (100.0, 100.2, 99.9, 100.0)  # noqa: E731  a path that never reaches a 99.75 stop
BASE = {"fee": 0.62, "slip_ticks": 1.0}
MON, TUE = dt.date(2024, 1, 8), dt.date(2024, 1, 9)
FRI = dt.date(2024, 1, 5)


def test_monday_vs_tuesday():
    sess = {FRI: session(FRI, flat), MON: session(MON, quiet), TUE: session(TUE, quiet)}
    trades, trace, _ = mb.run_arm("M", sess, BASE)
    check(len(trades) == 1 and trades[0]["date"] == MON, "Monday arm trades only on Monday")
    check(trades[0]["entry_mod"] == mb.RTH_OPEN + 1, "entry at the 09:31 open")
    check(trades[0]["entry"] == 100.25, "entry pays one tick of slippage")
    check(trades[0]["reason"] == "time" and trades[0]["exit_mod"] == mb.EXIT_MIN, "flat exit at 15:58")
    check(abs(trades[0]["stop"] - (100.25 - 0.5 * 1.0)) < 1e-9, "stop = entry - 0.5 x previous session range (1.0)")
    check(trades[0]["net"] == round((99.75 - 100.25) * 2 - 1.24, 2), "net = slippage both ways plus fees")


def test_monday_stop_and_gap():
    def path(m):
        if m < 10 * 60:
            return (100.0, 100.2, 99.9, 100.0)
        if m == 10 * 60:
            return (98.0, 98.2, 97.5, 97.8)  # gap through the 99.75 stop
        return (97.8, 98.0, 97.5, 97.8)
    sess = {FRI: session(FRI, flat), MON: session(MON, path)}
    trades, _, _ = mb.run_arm("M", sess, BASE)
    t = trades[0]
    check(t["reason"] == "stop_gap" and t["exit_mod"] == 10 * 60, "gap through the stop exits on that bar")
    check(t["exit"] == 98.0 - 0.25, "gap stop fills at the open minus slippage, not at the stop")


def test_ib_uses_only_first_60_bars():
    def path(m):
        if m < mb.IB_END:
            return (100.0, 101.0, 99.0, 100.0)
        if m < 11 * 60:
            return (100.0, 100.5, 99.5, 100.0)
        if m == 11 * 60:
            return (100.0, 101.6, 100.0, 101.5)  # first close above IB high 101.0
        return (101.6, 103.0, 101.5, 102.9)      # target 101.75 + 2.0 = 103.75 not reached; trail to 15:58
    sess = {MON: session(MON, path)}
    hi, lo = mb.ib_levels(sess[MON])
    check((hi, lo) == (101.0, 99.0), "IB high/low from 09:30-10:29 only")
    trades, trace, _ = mb.run_arm("B", sess, BASE)
    t = trades[0]
    check(t["dir"] == 1 and t["entry_mod"] == 11 * 60 + 1, "long entry on the bar after the first close above the IB high")
    check(t["entry"] == 101.6 + 0.25 and abs(t["stop"] - 100.0) < 1e-9 and abs(t["target"] - (101.85 + 2.0)) < 1e-9, "entry/stop(mid)/target(1x range)")
    sigs = [x for x in trace if x["event"] == "signal"]
    check(len(sigs) == 1 and sigs[0]["mod"] == 11 * 60, "exactly one signal, at the breakout close")


def test_ib_short_target_and_same_bar_ambiguity():
    def path(m):
        if m < mb.IB_END:
            return (100.0, 101.0, 99.0, 100.0)
        if m == mb.IB_END:
            return (99.0, 99.2, 98.5, 98.8)   # close below IB low 99.0 -> short signal
        if m == mb.IB_END + 1:
            return (98.8, 98.9, 98.7, 98.8)   # entry bar: open 98.8 -> entry 98.55 after slippage
        if m == mb.IB_END + 2:
            return (98.8, 100.5, 96.0, 97.0)  # touches stop (100.0) and target (96.55) in one bar -> stop
        return (97.0, 97.2, 96.8, 97.0)
    sess = {MON: session(MON, path)}
    trades, _, _ = mb.run_arm("B", sess, BASE)
    t = trades[0]
    check(t["dir"] == -1 and t["entry"] == 98.8 - 0.25, "short entry at next open minus slippage")
    check(t["reason"] == "stop" and t["exit"] == 100.0 + 0.25, "same-bar stop and target resolves to the stop, with slippage")


def test_ib_no_breakout_and_range_filter():
    sess = {MON: session(MON, lambda m: (100.0, 100.5, 99.5, 100.0))}  # range 1.0 = 1% -> ok, no breakout
    trades, _, skips = mb.run_arm("B", sess, BASE)
    check(len(trades) == 0 and skips.get("no_breakout") == 1, "no breakout -> no trade, counted")
    sess2 = {MON: session(MON, lambda m: (100.0, 100.05, 99.95, 100.0))}  # 0.1% range -> filtered
    trades2, _, skips2 = mb.run_arm("B", sess2, BASE)
    check(len(trades2) == 0 and skips2.get("ib_range_filter") == 1, "narrow IB is skipped by the declared filter")


def test_combined_simultaneous_and_limits():
    def path(m):
        if m < mb.IB_END:
            return (100.0, 100.4, 99.8, 100.0)      # IB 99.8-100.4 (0.6%), Monday stop 99.75 untouched
        if m == mb.IB_END:
            return (100.4, 100.95, 100.3, 100.9)    # IB break up while the Monday long is open
        return (100.9, 101.0, 100.8, 100.9)
    sess = {FRI: session(FRI, flat), MON: session(MON, path)}
    trades, trace, skips = mb.run_arm("C", sess, BASE)
    check(len(trades) == 1 and trades[0]["reason"] == "time", "combined arm holds one position: Monday long only")
    check(skips.get("signal_while_in_position") == 1, "the IB signal is logged and skipped while in position")
    check(any(x["event"] == "signal" for x in trace), "signal appears in the trace even though not acted on")
    # Tuesday: no Monday long, the IB signal is taken
    sess2 = {MON: session(MON, flat), TUE: session(TUE, path)}
    trades2, _, _ = mb.run_arm("C", sess2, BASE)
    check(len(trades2) == 1 and trades2[0]["arm"] == "C" and trades2[0]["entry_mod"] == mb.IB_END + 1, "on a non-Monday the combined arm takes the IB break")


def test_missing_open_bar_and_incomplete_session():
    s = session(MON, flat)
    del s[mb.RTH_OPEN]
    trades, _, skips = mb.run_arm("M", {FRI: session(FRI, flat), MON: s}, BASE)
    check(len(trades) == 0 and skips.get("missing_open_bar") == 1, "a session without the 09:30 bar is skipped")
    s2 = session(MON, flat, end=10 * 60 + 15)  # incomplete IB (also lacks the 15:58 bar)
    trades2, _, skips2 = mb.run_arm("B", {MON: s2}, BASE)
    check(len(trades2) == 0 and skips2.get("early_close_or_holiday") == 1, "a session without the 15:58 bar is skipped before any signal")
    # a holiday Monday (Globex half day to 13:00 ET) must not produce a Monday long
    s3 = session(MON, quiet, end=13 * 60)
    trades3, _, skips3 = mb.run_arm("M", {FRI: session(FRI, flat), MON: s3}, BASE)
    check(len(trades3) == 0 and skips3.get("early_close_or_holiday") == 1, "holiday Monday half-session -> no Monday trade")


def test_prop_breach_from_unrealised_loss_and_forced_close():
    r = mb.PropRules()
    r.consistency = "off"
    r.min_trading_days = 1
    ts0 = dt.datetime(2024, 1, 8, 9, 31, tzinfo=ET).astimezone(UTC)
    sim = mb.PropSim(r, ts0)
    sim.fill(ts0, True, 40, 20000.0)
    sim.mark(ts0 + dt.timedelta(minutes=1), 19975.0)  # 40 x -25 x $2 = -$2,000 unrealised
    check(sim.failed and sim.position == 0, "unrealised loss at the MLL fails and liquidates")
    sim2 = mb.PropSim(r, ts0)
    sim2.fill(ts0, True, 1, 20000.0)
    sim2.extremes(ts0 + dt.timedelta(minutes=1), 20100.0, 18990.0)  # adverse extreme first: -1010 x 2 = -2020
    check(sim2.failed, "adverse intrabar extreme breaches before the favourable one")
    sim3 = mb.PropSim(r, ts0)
    late = dt.datetime(2024, 1, 8, 16, 5, tzinfo=ET).astimezone(UTC)  # 15:05 CT
    sim3.fill(late, True, 1, 20000.0)
    sim3.mark(late + dt.timedelta(minutes=7), 20001.0)  # 15:12 CT -> flattened
    check(sim3.position == 0 and any(e["kind"] == "flatten" for e in sim3.events), "forced flat at 15:10 CT")
    check(not sim3.can_trade(late + dt.timedelta(minutes=7)), "no new entry after the cutoff")


def test_prop_dst_boundary():
    """The session clock must follow America/Chicago across the March DST change."""
    r = mb.PropRules()
    sim = mb.PropSim(r, dt.datetime(2024, 3, 8, 15, 0, tzinfo=UTC))
    # 2024-03-11 (CDT): 15:09 CT == 20:09Z is still before the 15:10 cutoff; with a fixed CST offset it would read 14:09 -> fine,
    # but 15:11 CT == 20:11Z must be flat; with a fixed CST offset it would read 14:11 and NOT flatten.
    t = dt.datetime(2024, 3, 11, 20, 5, tzinfo=UTC)  # 15:05 CDT
    sim.fill(t, True, 1, 18000.0)
    sim.mark(dt.datetime(2024, 3, 11, 20, 11, tzinfo=UTC), 18001.0)  # 15:11 CDT
    check(sim.position == 0, "DST-aware clock flattens at 15:10 CDT")
    k1 = sim.day_key(dt.datetime(2024, 3, 11, 21, 59, tzinfo=UTC))  # 16:59 CDT, same trading day
    k2 = sim.day_key(dt.datetime(2024, 3, 11, 22, 0, tzinfo=UTC))   # 17:00 CDT, next trading day
    check(k2 == k1 + dt.timedelta(days=1), "trading day rolls at 17:00 local on a DST day")


def test_prop_trailing_eod_and_pass():
    r = mb.PropRules()
    r.consistency = "off"
    r.min_trading_days = 2
    d1 = dt.datetime(2024, 1, 8, 15, 0, tzinfo=UTC)
    sim = mb.PropSim(r, d1)
    sim.fill(d1, True, 10, 20000.0)
    sim.fill(d1 + dt.timedelta(minutes=5), False, 10, 20100.0)  # +$2,000 gross - fees 12.4
    sim.finish(d1 + dt.timedelta(minutes=10))
    check(abs(sim.mll - (50000 + 2000 - 12.4 - 2000)) < 1e-6, "EOD trail follows the closing balance")
    check(not sim.passed, "one day is below the minimum trading days")
    d2 = d1 + dt.timedelta(days=1)
    sim.fill(d2, True, 10, 20000.0)
    sim.fill(d2 + dt.timedelta(minutes=5), False, 10, 20060.0)  # +$1,200 gross
    sim.finish(d2 + dt.timedelta(minutes=10))
    check(sim.passed, "target met with two trading days passes")
    check(abs(sim.mll - 50000.0) < 1e-6, "the trailing threshold locks at the starting balance")


if __name__ == "__main__":
    for name, fn in sorted(globals().items()):
        if name.startswith("test_") and callable(fn):
            fn()
    if failures:
        print(f"{failures} of {checks} checks failed")
        sys.exit(1)
    print(f"Monday/IB backend and prop-rule port: {checks} checks passed")
