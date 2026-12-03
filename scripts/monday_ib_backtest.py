#!/usr/bin/env python3
"""Monday-long and 60-minute initial-balance breakout on NQ/MNQ 1-minute bars, with a prop-firm
rules overlay. Pre-registered in docs/research/2026-12-03/PREREG_MONDAY_IB.md. This is an
INTERPRETATION of an undisclosed Reddit rule set, not a replication.

Research backend only: replays bars, writes a trace of every signal/entry/exit/skip, never
touches a broker. The prop-rule engine is a line-for-line port of src/PropFirm.cpp with a tz-aware
session clock (America/Chicago); tests/monday_ib_tests.py cross-checks it against the C++ layer.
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
from collections import defaultdict
from pathlib import Path
from zoneinfo import ZoneInfo

ET = ZoneInfo("America/New_York")
CT = ZoneInfo("America/Chicago")
UTC = dt.timezone.utc

MULT, TICK = 2.0, 0.25            # MNQ
RTH_OPEN, IB_END, LAST_ENTRY, EXIT_MIN = 9 * 60 + 30, 10 * 60 + 30, 14 * 60, 15 * 60 + 58
COSTS = {"base": {"fee": 0.62, "slip_ticks": 1.0}, "stress": {"fee": 0.62, "slip_ticks": 3.0}}
IB_MIN_PCT, IB_MAX_PCT = 0.002, 0.020
STAGES = {"dev": (dt.date(2022, 1, 3), dt.date(2024, 6, 28)), "eval": (dt.date(2024, 7, 1), dt.date(2026, 6, 30))}


def sha256(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


# ----------------------------------------------------------------------------- data
class Bar:
    __slots__ = ("ts", "mod", "o", "h", "l", "c")

    def __init__(self, ts, o, h, l, c):
        self.ts = ts
        et = ts.astimezone(ET)
        self.mod = et.hour * 60 + et.minute
        self.o, self.h, self.l, self.c = o, h, l, c


def load_sessions(path, start=None, end=None):
    """RTH bars grouped by ET calendar date (trade date for RTH), mod -> Bar."""
    sessions = defaultdict(dict)
    with open(path) as fh:
        for r in csv.DictReader(fh):
            ts = dt.datetime.strptime(r["date"], "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)
            et = ts.astimezone(ET)
            mod = et.hour * 60 + et.minute
            if mod < RTH_OPEN or mod >= 16 * 60:
                continue
            d = et.date()
            if (start and d < start) or (end and d > end):
                continue
            sessions[d][mod] = Bar(ts, float(r["open"]), float(r["high"]), float(r["low"]), float(r["close"]))
    return dict(sorted(sessions.items()))


# ----------------------------------------------------------------------------- prop rules (port)
class PropRules:
    def __init__(self, path=None):
        self.starting_balance, self.profit_target, self.max_loss_limit = 50000.0, 3000.0, 2000.0
        self.mll_mode, self.mll_locks, self.unrealized_counts = "trailing_eod", True, True
        self.consistency, self.consistency_threshold, self.min_trading_days = "percent_of_profit_target", 0.55, 2
        self.max_contracts_mini, self.micro_per_mini, self.instrument_is_micro, self.daily_loss_limit = 5, 10, True, 0.0
        self.session_open_minute, self.session_close_minute, self.no_new_after_minute, self.flatten_at_close = 17 * 60, 15 * 60 + 10, 15 * 60 + 8, True
        self.commission, self.exchange_fee, self.slippage_ticks, self.tick_size, self.tick_value = 0.37, 0.25, 1.0, 0.25, 0.50
        self.session_tz = "America/Chicago"
        if path:
            for line in Path(path).read_text().splitlines():
                line = line.split("#", 1)[0].strip()
                if not line or "=" not in line:
                    continue
                k, v = (x.strip() for x in line.split("=", 1))
                num = {"starting_balance", "profit_target", "max_loss_limit", "consistency_threshold", "daily_loss_limit",
                       "commission_per_contract_side", "exchange_fee_per_contract_side", "slippage_ticks", "tick_size", "tick_value"}
                ints = {"min_trading_days", "max_contracts_mini", "micro_per_mini", "session_open_minute", "session_close_minute", "no_new_after_minute"}
                bools = {"mll_locks_at_start_balance": "mll_locks", "unrealized_counts": "unrealized_counts", "instrument_is_micro": "instrument_is_micro", "flatten_at_close": "flatten_at_close"}
                if k in num:
                    setattr(self, {"commission_per_contract_side": "commission", "exchange_fee_per_contract_side": "exchange_fee"}.get(k, k), float(v))
                elif k in ints:
                    setattr(self, k, int(v))
                elif k in bools:
                    setattr(self, bools[k], v in ("yes", "true", "1"))
                elif k in ("mll_mode", "consistency", "session_tz", "name", "version", "source"):
                    setattr(self, k, v)

    @property
    def multiplier(self):
        return self.tick_value / self.tick_size

    @property
    def cap(self):
        return self.max_contracts_mini * self.micro_per_mini if self.instrument_is_micro else self.max_contracts_mini


class PropSim:
    """Port of algo::prop::Simulator with a tz-aware session clock."""

    def __init__(self, rules: PropRules, start_ts: dt.datetime):
        self.r = rules
        self.tz = ZoneInfo(rules.session_tz)
        self.balance = self.day_start = rules.starting_balance
        self.realised = 0.0
        self.peak_eod = rules.starting_balance
        self.mll = rules.starting_balance - rules.max_loss_limit
        self.best_day = 0.0
        self.position, self.avg, self.last = 0, 0.0, 0.0
        self.trading_days = 0
        self.passed = self.failed = self.day_locked = self.day_ended = False
        self.verdict = "evaluating"
        self.events = []
        self.day = self.day_key(start_ts)

    def local(self, ts):
        lt = ts.astimezone(self.tz)
        return lt, lt.hour * 60 + lt.minute

    def day_key(self, ts):
        lt, m = self.local(ts)
        d = lt.date()
        return d if m >= self.r.session_open_minute else d - dt.timedelta(days=1)

    def fee(self, n):
        return n * (self.r.commission + self.r.exchange_fee)

    def equity(self, price=None):
        p = price if price is not None else (self.last if self.last > 0 else self.avg)
        return self.balance + self.position * (p - self.avg) * self.r.multiplier

    def log(self, ts, kind, detail):
        self.events.append({"ts": ts.isoformat(), "kind": kind, "detail": detail, "equity": round(self.equity(), 2)})

    def can_trade(self, ts):
        if self.failed or self.passed or self.day_locked:
            return False
        _, m = self.local(ts)
        in_session = m >= self.r.session_open_minute or m < self.r.session_close_minute
        entry_ok = m >= self.r.session_open_minute or m < self.r.no_new_after_minute
        return in_session and entry_ok

    def flatten(self, ts, price, why):
        if self.position == 0:
            return
        pnl = (price - self.avg) * self.position * self.r.multiplier
        fee = self.fee(abs(self.position))
        self.balance += pnl - fee
        self.realised += pnl - fee
        self.position, self.avg = 0, 0.0
        self.log(ts, "flatten", f"{why} @ {price}")

    def enforce_close(self, ts):
        if not self.r.flatten_at_close or self.position == 0:
            return
        _, m = self.local(ts)
        if self.r.session_close_minute <= m < self.r.session_open_minute:
            self.flatten(ts, self.last if self.last > 0 else self.avg, "session close")

    def end_day(self, ts):
        if self.day_ended:
            return
        self.day_ended = True
        if self.r.flatten_at_close and self.position:
            self.flatten(ts, self.last if self.last > 0 else self.avg, "forced flat at session close")
        day_pnl = self.balance - self.day_start
        if self.r.daily_loss_limit > 0 and day_pnl <= -self.r.daily_loss_limit:
            self.day_locked = True
        if day_pnl != 0.0 or self.position:
            self.trading_days += 1
        self.best_day = max(self.best_day, day_pnl)
        self.peak_eod = max(self.peak_eod, self.balance)
        if self.r.mll_mode == "trailing_eod":
            cand = self.balance - self.r.max_loss_limit
            if self.r.mll_locks:
                cand = min(cand, self.r.starting_balance)
            if cand > self.mll:
                self.mll = cand
                self.log(ts, "threshold", f"end-of-day trail: mll={self.mll:.2f}")
        self.log(ts, "day", f"close balance={self.balance:.2f} pnl={day_pnl:.2f} mll={self.mll:.2f}")
        self.try_pass()

    def roll(self, ts):
        self.enforce_close(ts)
        k = self.day_key(ts)
        if k == self.day:
            return
        self.end_day(ts)
        self.day, self.day_ended, self.day_start, self.day_locked = k, False, self.balance, False

    def finish(self, ts):
        self.roll(ts)
        self.end_day(ts)

    def effective_target(self):
        t = self.r.profit_target
        if self.r.consistency == "percent_of_profit_target" and self.r.consistency_threshold > 0 and self.best_day > 0:
            t = max(t, self.best_day / self.r.consistency_threshold)
        return t

    def try_pass(self):
        if self.failed or self.passed:
            return
        total = self.balance - self.r.starting_balance
        if total + 1e-9 < self.effective_target() or self.trading_days < self.r.min_trading_days:
            return
        if self.r.consistency == "percent_of_total_profit" and total > 0 and self.best_day > self.r.consistency_threshold * total:
            return
        self.passed, self.verdict = True, "evaluation passed (funded phase is separate and not a payout)"
        self.events.append({"ts": None, "kind": "pass", "detail": f"target={self.effective_target():.2f} balance={self.balance:.2f} days={self.trading_days}", "equity": round(self.balance, 2)})

    def check_breach(self, ts, price):
        if self.failed or self.passed:
            return
        eq = self.equity(price) if self.r.unrealized_counts else self.balance
        if eq > self.mll + 1e-9:
            return
        self.failed, self.verdict = True, "maximum loss limit breached"
        self.log(ts, "breach", f"equity={eq:.2f} mll={self.mll:.2f} at {price}")
        self.flatten(ts, price, "forced liquidation on breach")
        self.log(ts, "fail", "maximum loss limit")

    def fill(self, ts, buy, n, price):
        self.roll(ts)
        if n <= 0 or price <= 0:
            self.log(ts, "reject", "invalid fill")
            return False
        if self.failed or self.passed:
            self.log(ts, "reject", "account closed: " + self.verdict)
            return False
        if not self.can_trade(ts):
            self.log(ts, "reject", "daily loss lock" if self.day_locked else "outside the allowed entry window")
            return False
        projected = self.position + (n if buy else -n)
        if abs(projected) > self.r.cap:
            self.log(ts, "reject", f"contract limit {self.r.cap}")
            return False
        fee = self.fee(n)
        self.balance -= fee
        self.realised -= fee
        if self.position == 0:
            self.position, self.avg = (n if buy else -n), price
        elif (self.position > 0) == buy:
            tot = abs(self.position) + n
            self.avg = (self.avg * abs(self.position) + price * n) / tot
            self.position = tot if buy else -tot
        else:
            closing = min(abs(self.position), n)
            pnl = (price - self.avg) * closing * (1 if self.position > 0 else -1) * self.r.multiplier
            self.balance += pnl
            self.realised += pnl
            self.position += closing if buy else -closing
            if self.position == 0:
                self.avg = 0.0
            if n > closing:
                self.position, self.avg = ((n - closing) if buy else -(n - closing)), price
        self.last = price
        self.log(ts, "fill", f"{'buy' if buy else 'sell'} {n} @ {price} fee={fee:.2f}")
        self.check_breach(ts, price)
        return True

    def mark(self, ts, price):
        self.roll(ts)
        if self.position:
            self.check_breach(ts, price)
        self.last = price
        if self.r.daily_loss_limit > 0 and not self.failed:
            day_pnl = self.equity(price) - self.day_start
            if day_pnl <= -self.r.daily_loss_limit and not self.day_locked:
                self.day_locked = True
                self.flatten(ts, price, "daily loss limit")

    def extremes(self, ts, high, low):
        self.roll(ts)
        if self.position == 0 or self.failed or self.passed:
            return
        self.check_breach(ts, low if self.position > 0 else high)


# ----------------------------------------------------------------------------- strategy
def slip(price, buy, ticks):
    return price + ticks * TICK if buy else price - ticks * TICK


def prev_session_range(sessions, dates, i):
    if i == 0:
        return None
    p = sessions[dates[i - 1]]
    hs = [b.h for b in p.values()]
    ls = [b.l for b in p.values()]
    return (max(hs) - min(ls)) if hs else None


def ib_levels(s):
    bars = [s[m] for m in range(RTH_OPEN, IB_END) if m in s]
    if len(bars) < 60:
        return None
    return max(b.h for b in bars), min(b.l for b in bars)


def manage(s, entry_mod, direction, entry_price, stop, target, cost, trace, d, arm):
    """Walk 1-minute bars from entry_mod to the exit; return trade dict. Stop wins same-bar ties;
    gap through stop fills at the open; targets fill at the limit; exit at 15:58 bar open."""
    mae = 0.0
    for m in range(entry_mod, EXIT_MIN + 1):
        b = s.get(m)
        if b is None:
            continue
        if m == EXIT_MIN:
            px = slip(b.o, direction < 0, cost["slip_ticks"])
            return close_trade(d, arm, direction, entry_mod, entry_price, m, px, "time", stop, target, cost, mae, trace)
        adverse = (b.l - entry_price) * direction if direction > 0 else (entry_price - b.h) * -1 * direction
        mae = min(mae, (b.l - entry_price) * MULT if direction > 0 else (entry_price - b.h) * MULT)
        stop_hit = b.l <= stop if direction > 0 else b.h >= stop
        tgt_hit = (target is not None) and (b.h >= target if direction > 0 else b.l <= target)
        if stop_hit:
            gap = (direction > 0 and b.o < stop) or (direction < 0 and b.o > stop)
            ref = b.o if gap else stop
            px = slip(ref, direction < 0, cost["slip_ticks"])
            return close_trade(d, arm, direction, entry_mod, entry_price, m, px, "stop_gap" if gap else "stop", stop, target, cost, mae, trace)
        if tgt_hit:
            return close_trade(d, arm, direction, entry_mod, entry_price, m, target, "target", stop, target, cost, mae, trace)
    last = max(s)
    b = s[last]
    px = slip(b.c, direction < 0, cost["slip_ticks"])
    return close_trade(d, arm, direction, entry_mod, entry_price, last, px, "data_end", stop, target, cost, mae, trace)


def close_trade(d, arm, direction, em, ep, xm, xp, reason, stop, target, cost, mae, trace):
    gross = (xp - ep) * direction * MULT
    fees = 2 * cost["fee"]
    net = gross - fees
    trace.append({"date": d, "arm": arm, "event": "exit", "mod": xm, "price": xp, "reason": reason})
    return {"date": d, "arm": arm, "dir": direction, "entry_mod": em, "entry": ep, "stop": stop, "target": target, "exit_mod": xm, "exit": xp,
            "reason": reason, "gross": round(gross, 2), "fees": fees, "net": round(net, 2), "mae_usd": round(mae, 2)}


def run_arm(arm, sessions, cost, rng=None, no_stop=False):
    """arm in {M, B, C, LONG_ALL, LONG_MON, RANDOM_B}. Returns (trades, trace, skips)."""
    dates = sorted(sessions)
    trades, trace, skips = [], [], defaultdict(int)
    for i, d in enumerate(dates):
        s = sessions[d]
        if RTH_OPEN not in s or (RTH_OPEN + 1) not in s:
            skips["missing_open_bar"] += 1
            continue
        if EXIT_MIN not in s:
            # Holiday or early-close session (Globex trades a 13:00 ET half day on cash-market
            # holidays such as MLK Day or Labor Day): the declared 15:58 exit does not exist, so
            # no entries. Counted, never traded. (Pre-registration amendment 1.)
            skips["early_close_or_holiday"] += 1
            continue
        in_pos_until = -1
        monday = d.weekday() == 0
        # --- Monday long / long controls
        if arm in ("M", "C", "LONG_ALL", "LONG_MON"):
            take = monday if arm in ("M", "C", "LONG_MON") else True
            if take:
                pr = prev_session_range(sessions, dates, i)
                if pr is None and arm in ("M", "C"):
                    skips["no_prev_range"] += 1
                else:
                    b = s[RTH_OPEN + 1]
                    ep = slip(b.o, True, cost["slip_ticks"])
                    stop = -1e18 if (no_stop or arm in ("LONG_ALL", "LONG_MON")) else ep - 0.5 * pr
                    trace.append({"date": d, "arm": arm, "event": "entry", "mod": RTH_OPEN + 1, "price": ep, "reason": "monday_long" if monday else "long_control"})
                    t = manage(s, RTH_OPEN + 1, 1, ep, stop, None, cost, trace, d, arm)
                    trades.append(t)
                    in_pos_until = t["exit_mod"]
        # --- IB breakout
        if arm in ("B", "C", "RANDOM_B"):
            lv = ib_levels(s)
            if lv is None:
                skips["incomplete_ib"] += 1
                continue
            hi, lo = lv
            rngp = hi - lo
            mid = (hi + lo) / 2
            ref = s[IB_END - 1].c
            if rngp < IB_MIN_PCT * ref or rngp > IB_MAX_PCT * ref:
                skips["ib_range_filter"] += 1
                trace.append({"date": d, "arm": arm, "event": "skip", "mod": IB_END, "price": ref, "reason": f"ib_range {rngp / ref:.4f}"})
                continue
            if arm == "RANDOM_B":
                b = s.get(IB_END)
                if b is None:
                    continue
                direction = rng.choice((1, -1))
                ep = slip(b.o, direction > 0, cost["slip_ticks"])
                stop = ep - direction * 0.5 * rngp
                target = ep + direction * rngp
                trades.append(manage(s, IB_END, direction, ep, stop, target, cost, trace, d, arm))
                continue
            signalled = False
            for m in range(IB_END, LAST_ENTRY):
                b = s.get(m)
                if b is None or (m + 1) not in s:
                    continue
                direction = 1 if b.c > hi else (-1 if b.c < lo else 0)
                if direction == 0:
                    continue
                signalled = True
                trace.append({"date": d, "arm": arm, "event": "signal", "mod": m, "price": b.c, "reason": "ib_break_up" if direction > 0 else "ib_break_down"})
                if m + 1 <= in_pos_until:
                    trace.append({"date": d, "arm": arm, "event": "skip", "mod": m, "price": b.c, "reason": "position_open"})
                    skips["signal_while_in_position"] += 1
                    break
                nb = s[m + 1]
                ep = slip(nb.o, direction > 0, cost["slip_ticks"])
                stop = mid
                target = ep + direction * rngp
                if (direction > 0 and ep <= stop) or (direction < 0 and ep >= stop):
                    skips["entry_beyond_stop"] += 1
                    break
                trace.append({"date": d, "arm": arm, "event": "entry", "mod": m + 1, "price": ep, "reason": "ib_breakout"})
                trades.append(manage(s, m + 1, direction, ep, stop, target, cost, trace, d, arm))
                break
            if not signalled:
                skips["no_breakout"] += 1
    return trades, trace, dict(skips)


def summarize(trades):
    nets = [t["net"] for t in trades]
    n = len(nets)
    if n < 2:
        return {"n": n, "net": round(sum(nets), 2) if nets else 0}
    wins = [x for x in nets if x > 0]
    losses = [x for x in nets if x <= 0]
    m, sd = statistics.fmean(nets), statistics.stdev(nets)
    top5 = sum(sorted(nets, reverse=True)[:5])
    # realised-only equity drawdown plus MAE (mark-to-market lower bound inside trades)
    eq = peak = dd = 0.0
    mtm_dd = 0.0
    for t in trades:
        mtm_dd = max(mtm_dd, peak - (eq + t["mae_usd"]))
        eq += t["net"]
        peak = max(peak, eq)
        dd = max(dd, peak - eq)
    return {"n": n, "gross": round(sum(t["gross"] for t in trades), 2), "fees": round(sum(t["fees"] for t in trades), 2), "net": round(sum(nets), 2),
            "mean": round(m, 2), "t": round(m / (sd / math.sqrt(n)), 2), "win_rate": round(len(wins) / n, 3),
            "profit_factor": round(sum(wins) / -sum(losses), 2) if losses and sum(losses) < 0 else None,
            "net_without_top5": round(sum(nets) - top5, 2), "max_dd_realised": round(dd, 2), "max_dd_mtm_lower_bound": round(mtm_dd, 2),
            "exits": {k: sum(1 for t in trades if t["reason"] == k) for k in ("stop", "stop_gap", "target", "time", "data_end")},
            "by_year": {y: round(sum(t["net"] for t in trades if t["date"].year == y), 2) for y in sorted({t["date"].year for t in trades})}}


# ----------------------------------------------------------------------------- prop evaluation
def prop_run(arm, sessions, cost, rules, start, end):
    """Replay arm from start until pass/fail/end with the prop rules on 1 contract."""
    dates = [d for d in sorted(sessions) if start <= d <= end]
    if not dates:
        return None
    sim = PropSim(rules, sessions[dates[0]][min(sessions[dates[0]])].ts)
    trades, _, _ = run_arm(arm, {d: sessions[d] for d in dates}, cost)
    by_day = defaultdict(list)
    for t in trades:
        by_day[t["date"]].append(t)
    breaches = liquidations = days = 0
    outcome, resolved_on = "unresolved", None
    for d in dates:
        s = sessions[d]
        todays = sorted(by_day.get(d, []), key=lambda t: t["entry_mod"])
        pos = None
        days += 1
        for m in sorted(s):
            b = s[m]
            if pos is None and todays and todays[0]["entry_mod"] == m:
                t = todays.pop(0)
                if sim.fill(b.ts, t["dir"] > 0, 1, t["entry"]):
                    pos = t
            if pos is not None and m == pos["exit_mod"]:
                sim.fill(b.ts, pos["dir"] < 0, 1, pos["exit"])
                pos = None
            if pos is not None:
                sim.extremes(b.ts, b.h, b.l)
            sim.mark(b.ts, b.c)
            if sim.failed:
                break
        if sim.failed:
            outcome, resolved_on = "failed", d
            breaches = 1
            liquidations = sum(1 for e in sim.events if e["kind"] == "flatten" and "breach" in e["detail"])
            break
        # end the trading day explicitly at the last RTH bar (next data day rolls it anyway)
        sim.finish(s[max(s)].ts) if d == dates[-1] else None
        if sim.passed:
            outcome, resolved_on = "passed", d
            break
        # force the EOD roll: feed a mark at 15:59 then the next day's first bar will roll
    if outcome == "unresolved":
        sim.finish(sessions[dates[-1]][max(sessions[dates[-1]])].ts)
        if sim.passed:
            outcome, resolved_on = "passed", dates[-1]
        elif sim.failed:
            outcome, resolved_on = "failed", dates[-1]
    return {"start": start, "end_of_window": end, "outcome": outcome, "resolved_on": resolved_on, "trading_days": days,
            "final_balance": round(sim.balance, 2), "mll_at_end": round(sim.mll, 2), "best_day": round(sim.best_day, 2),
            "effective_target": round(sim.effective_target(), 2), "breaches": breaches, "forced_liquidations": liquidations,
            "trades": len(trades), "events": sim.events}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--bars", required=True)
    ap.add_argument("--stage", choices=list(STAGES), required=True)
    ap.add_argument("--arms", default="M,B,C")
    ap.add_argument("--rules", default="configs/prop-topstep-50k.conf")
    ap.add_argument("--seeds", type=int, default=500)
    ap.add_argument("--out", default="research/monday-ib/runs")
    args = ap.parse_args()
    lo, hi = STAGES[args.stage]
    sessions = load_sessions(args.bars, lo - dt.timedelta(days=7), hi)
    stage_sessions = {d: s for d, s in sessions.items() if lo <= d <= hi}
    stamp = dt.datetime.now(UTC).strftime("%Y%m%dT%H%M%SZ")
    out = Path(args.out) / f"{args.stage}_{stamp}"
    out.mkdir(parents=True, exist_ok=False)
    try:
        commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    except Exception:
        commit = "unknown"
    rules = PropRules(args.rules)
    report = {"stage": args.stage, "sessions": len(stage_sessions), "arms": {}, "controls": {}, "prop": {}}
    arms = args.arms.split(",")
    for arm in arms:
        res = {}
        for cname, cost in COSTS.items():
            trades, trace, skips = run_arm(arm, sessions, cost)
            trades = [t for t in trades if lo <= t["date"] <= hi]
            res[cname] = summarize(trades)
            res[cname]["skips"] = skips
            if cname == "base":
                with (out / f"trades_{arm}.csv").open("w", newline="") as fh:
                    w = csv.DictWriter(fh, fieldnames=list(trades[0].keys()) if trades else ["date"])
                    w.writeheader()
                    w.writerows(trades)
                with (out / f"trace_{arm}.csv").open("w", newline="") as fh:
                    w = csv.DictWriter(fh, fieldnames=["date", "arm", "event", "mod", "price", "reason"])
                    w.writeheader()
                    w.writerows([x for x in trace if lo <= x["date"] <= hi])
        report["arms"][arm] = res
        # prop multi-start
        starts = []
        cur = None
        for d in sorted(stage_sessions):
            if cur != (d.year, d.month):
                cur = (d.year, d.month)
                starts.append(d)
        runs = []
        for sd in starts:
            r = prop_run(arm, sessions, COSTS["base"], rules, sd, hi)
            if r:
                ev = r.pop("events")
                runs.append(r)
                if sd == starts[0]:
                    with (out / f"prop_events_{arm}_first_start.csv").open("w", newline="") as fh:
                        w = csv.DictWriter(fh, fieldnames=["ts", "kind", "detail", "equity"])
                        w.writeheader()
                        w.writerows(ev)
        with (out / f"prop_runs_{arm}.csv").open("w", newline="") as fh:
            w = csv.DictWriter(fh, fieldnames=list(runs[0].keys()))
            w.writeheader()
            w.writerows(runs)
        passed = [r for r in runs if r["outcome"] == "passed"]
        failed = [r for r in runs if r["outcome"] == "failed"]
        lens = [r["trading_days"] for r in runs if r["outcome"] != "unresolved"]
        report["prop"][arm] = {"starts": len(runs), "passed": len(passed), "failed": len(failed), "unresolved": len(runs) - len(passed) - len(failed),
                               "days_to_pass_median": statistics.median([r["trading_days"] for r in passed]) if passed else None,
                               "days_to_fail_median": statistics.median([r["trading_days"] for r in failed]) if failed else None,
                               "median_window_days": statistics.median(lens) if lens else None,
                               "window_overlap_note": "starts are 1 month (~21 sessions) apart; a median window longer than 21 sessions means consecutive windows overlap and are not independent"}
    # controls
    for name, kw in (("LONG_ALL", {}), ("LONG_MON", {})):
        trades, _, _ = run_arm(name, sessions, COSTS["base"])
        trades = [t for t in trades if lo <= t["date"] <= hi]
        report["controls"][name] = summarize(trades)
    la, _, _ = run_arm("LONG_ALL", sessions, COSTS["base"])
    report["controls"]["LONG_ALL_by_weekday"] = {wd: summarize([t for t in la if lo <= t["date"] <= hi and t["date"].weekday() == i]).get("mean") for i, wd in enumerate(("Mon", "Tue", "Wed", "Thu", "Fri"))}
    if "B" in arms or "C" in arms:
        rng = random.Random(20261203)
        totals = sorted(sum(t["net"] for t in run_arm("RANDOM_B", sessions, COSTS["base"], rng=rng)[0] if lo <= t["date"] <= hi) for _ in range(args.seeds))
        actual = report["arms"].get("B", {}).get("base", {}).get("net", 0.0)
        report["controls"]["RANDOM_B"] = {"seeds": args.seeds, "p5": totals[int(0.05 * len(totals))], "p50": totals[len(totals) // 2], "p95": totals[int(0.95 * len(totals))],
                                          "B_actual": actual, "B_percentile": round(sum(1 for x in totals if x < actual) / len(totals), 3)}
    (out / "manifest.json").write_text(json.dumps({"bars": args.bars, "bars_sha256": sha256(args.bars), "rules": args.rules, "rules_sha256": sha256(args.rules),
                                                   "commit": commit, "command": " ".join(sys.argv), "generated_utc": stamp, "stage": [str(lo), str(hi)],
                                                   "costs": COSTS, "ib_filter": [IB_MIN_PCT, IB_MAX_PCT]}, indent=2))
    (out / "summary.json").write_text(json.dumps(report, indent=2, default=str))
    for arm, res in report["arms"].items():
        b = res["base"]
        print(f"{arm}: n={b.get('n')} gross {b.get('gross')} net {b.get('net')} mean {b.get('mean')} t {b.get('t')} win {b.get('win_rate')} PF {b.get('profit_factor')} "
              f"w/o top5 {b.get('net_without_top5')} DD {b.get('max_dd_realised')} (MTM lb {b.get('max_dd_mtm_lower_bound')}) exits {b.get('exits')} | stress net {res['stress'].get('net')} | skips {b.get('skips')}")
        print("   by year:", b.get("by_year"), "| prop:", report["prop"][arm])
    print("controls:", {k: (v.get("mean"), v.get("n")) if isinstance(v, dict) and "mean" in v else v for k, v in report["controls"].items()})
    print("written:", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
