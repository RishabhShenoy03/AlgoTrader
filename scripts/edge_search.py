#!/usr/bin/env python3
"""Pre-registered edge search on GC bars (hourly or 15-minute).

See docs/research/2026-12-01/EDGE_SEARCH_PREREG.md (experiment 1, hourly) and
EDGE_SEARCH_PREREG_3_15MIN.md (experiment 3, 15-minute). Arms: W1 Asia long, W2 NY short,
M1/M2 intraday momentum, C1 CRT at the bar resolution, F1 London PM fix window (15m only),
plus the declared controls. Every run writes a manifest with the input hash, git commit and
command. Nothing here connects to a broker.

Slots are ET minutes-of-day of the bar start, in session order 18:00 .. 16:45 (or 16:00 hourly).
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
UTC = dt.timezone.utc
MULT = 10.0          # 1 MGC
TICK = 0.1

STAGES = {
    "dev": (dt.date(2024, 7, 15), dt.date(2025, 9, 30)),
    "eval": (dt.date(2025, 10, 1), dt.date(2026, 11, 27)),
    "dev3": (dt.date(2010, 7, 1), dt.date(2019, 12, 31)),
    "eval3": (dt.date(2020, 1, 1), dt.date(2026, 6, 30)),
}
COSTS = {
    "base": {"fee": 0.96, "ticks": 1.0},
    "stress": {"fee": 1.20, "ticks": 3.0},
}
CRT_EXTRA_BPS = {"crt2bps": 2.0, "crt10bps": 10.0}
HM = lambda h, m=0: h * 60 + m  # noqa: E731


def build_slots(res: int):
    slots = []
    m = HM(18)
    while True:
        slots.append(m % 1440)
        m += res
        if m % 1440 == HM(17):
            break
    return slots


# ----------------------------------------------------------------------------- data
class Bar:
    __slots__ = ("ts", "et", "td", "mod", "o", "h", "l", "c", "jump")

    def __init__(self, ts, o, h, l, c):
        self.ts = ts
        self.et = ts.astimezone(ET)
        self.td = (self.et + dt.timedelta(hours=6)).date()
        self.mod = self.et.hour * 60 + self.et.minute
        self.o, self.h, self.l, self.c = o, h, l, c
        self.jump = False


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def load_bars(path: Path, jump_pct: float, res: int, slot_set):
    bars, dropped = [], defaultdict(int)
    with path.open() as fh:
        for row in csv.DictReader(fh):
            ts = dt.datetime.strptime(row["date"], "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)
            if ts.minute % res or ts.second:
                dropped["off_grid"] += 1
                continue
            bars.append(Bar(ts, float(row["open"]), float(row["high"]), float(row["low"]), float(row["close"])))
    bars.sort(key=lambda b: b.ts)
    uniq, seen = [], set()
    for b in bars:
        if b.ts in seen:
            dropped["duplicate"] += 1
            continue
        seen.add(b.ts)
        uniq.append(b)
    for prev, cur in zip(uniq, uniq[1:]):
        if cur.td == prev.td and abs(cur.o / prev.c - 1.0) * 100.0 > jump_pct:
            cur.jump = True
            dropped["jump_flagged"] += 1
    sessions = defaultdict(dict)
    for b in uniq:
        if b.mod in slot_set:
            sessions[b.td][b.mod] = b
        else:
            dropped["outside_slots"] += 1
    return sessions, dict(dropped)


# ----------------------------------------------------------------------------- costs
def round_adverse(price: float, buy: bool) -> float:
    units = price / TICK
    return (math.ceil(units - 1e-9) if buy else math.floor(units + 1e-9)) * TICK


def fill(price: float, side_buy: bool, ticks: float) -> float:
    slipped = price + (ticks * TICK if side_buy else -ticks * TICK)
    return round_adverse(slipped, side_buy)


class Grid:
    def __init__(self, res: int):
        self.res = res
        self.slots = build_slots(res)
        self.idx = {m: i for i, m in enumerate(self.slots)}

    def window(self, start_mod: int, nbars: int):
        """Slots from the entry bar through the exit bar (nbars later); None if it leaves the session."""
        i = self.idx.get(start_mod)
        if i is None or i + nbars > len(self.slots) - 1:
            return None
        return self.slots[i:i + nbars + 1]

    def hold_slots(self, start_mod: int, nbars: int):
        """Slots of nbars held bars starting at start_mod (inclusive), None if past session end."""
        i = self.idx.get(start_mod)
        if i is None or i + nbars > len(self.slots):
            return None
        return self.slots[i:i + nbars]

    def bars(self, minutes: int) -> int:
        return minutes // self.res


def clean(session: dict, slots) -> bool:
    if any(s not in session for s in slots):
        return False
    return not any(session[s].jump for s in slots[1:])


# ----------------------------------------------------------------------------- arms
def window_trade(grid, session, start_mod, minutes, direction, cost):
    slots = grid.window(start_mod, grid.bars(minutes))
    if slots is None or not clean(session, slots):
        return None
    entry_ref, exit_ref = session[slots[0]].o, session[slots[-1]].o
    entry = fill(entry_ref, direction == 1, cost["ticks"])
    exit_ = fill(exit_ref, direction == -1, cost["ticks"])
    return {"td": session[slots[0]].td, "entry_time": session[slots[0]].ts, "exit_time": session[slots[-1]].ts,
            "dir": direction, "entry_ref": entry_ref, "exit_ref": exit_ref, "entry": entry, "exit": exit_,
            "gross": direction * (exit_ref - entry_ref) * MULT, "net": direction * (exit_ - entry) * MULT - 2 * cost["fee"]}


def momentum_trade(grid, session, signal_from, signal_to, trade_from, hold_minutes, exit_at_close, cost):
    if any(s not in session for s in (signal_from, signal_to, trade_from)):
        return None
    sig = session[signal_to].o - session[signal_from].o
    if sig == 0 or session[trade_from].jump:
        return None
    direction = 1 if sig > 0 else -1
    if exit_at_close:
        slots = grid.hold_slots(trade_from, grid.bars(hold_minutes))
        if slots is None or not clean(session, slots):
            return None
        exit_ref = session[slots[-1]].c
    else:
        slots = grid.window(trade_from, grid.bars(hold_minutes))
        if slots is None or not clean(session, slots):
            return None
        exit_ref = session[slots[-1]].o
    entry_ref = session[trade_from].o
    entry = fill(entry_ref, direction == 1, cost["ticks"])
    exit_ = fill(exit_ref, direction == -1, cost["ticks"])
    return {"td": session[trade_from].td, "entry_time": session[trade_from].ts, "exit_time": session[slots[-1]].ts,
            "dir": direction, "signal": sig, "entry_ref": entry_ref, "exit_ref": exit_ref, "entry": entry,
            "exit": exit_, "gross": direction * (exit_ref - entry_ref) * MULT,
            "net": direction * (exit_ - entry) * MULT - 2 * cost["fee"],
            "last_ret": (exit_ref - entry_ref) / entry_ref, "prior_ret": sig / session[signal_from].o}


CRT_BUCKETS = [HM(18), HM(22), HM(2), HM(6), HM(10)]  # 4-hour candles


def crt_candles(grid, session):
    n = grid.bars(240)
    out = []
    for start in CRT_BUCKETS:
        slots = grid.hold_slots(start, n)
        if slots is None or any(s not in session for s in slots):
            out.append(None)
            continue
        bs = [session[s] for s in slots]
        out.append({"start": start, "end_slot": slots[-1], "o": bs[0].o, "c": bs[-1].c,
                    "h": max(b.h for b in bs), "l": min(b.l for b in bs)})
    return out


def crt_exit(grid, session, entry_slot, direction, stop, target, max_bars):
    slots = grid.hold_slots(entry_slot, max_bars)
    if slots is None or any(s not in session for s in slots):
        return None
    for i, s in enumerate(slots):
        b = session[s]
        if i > 0 and b.jump:
            return None
        stop_hit = b.l <= stop if direction == 1 else b.h >= stop
        target_hit = b.h >= target if direction == 1 else b.l <= target
        gap = (direction == 1 and b.o < stop) or (direction == -1 and b.o > stop)
        if stop_hit:
            return (b.o if gap else stop), "stop", s
        if target_hit:
            return target, "target", s
        if i == len(slots) - 1:
            return b.c, "time", s
    return None


def crt_trades(grid, session, cost, rng=None, mode="signal"):
    candles = crt_candles(grid, session)
    trades, skips = [], defaultdict(int)
    busy_until = -1
    hold = grid.bars(240)
    for i in range(len(CRT_BUCKETS) - 1):
        rng_c, sw = candles[i], candles[i + 1]
        if rng_c is None or sw is None:
            skips["incomplete_candle"] += 1
            continue
        ei = grid.idx[sw["end_slot"]] + 1
        if ei >= len(grid.slots) or grid.hold_slots(grid.slots[ei], hold) is None:
            skips["session_end"] += 1
            continue
        entry_slot = grid.slots[ei]
        swept_low, swept_high = sw["l"] < rng_c["l"], sw["h"] > rng_c["h"]
        inside = rng_c["l"] < sw["c"] < rng_c["h"]
        if mode in ("signal", "random"):
            if swept_low and swept_high:
                skips["double_sided"] += 1
                continue
            if (swept_low or swept_high) and not inside:
                skips["close_outside"] += 1
                continue
            if not (swept_low or swept_high):
                continue
            direction = 1 if swept_low else -1
            stop = sw["l"] if direction == 1 else sw["h"]
            target = rng_c["h"] if direction == 1 else rng_c["l"]
        else:
            direction = 1 if mode == "long" else -1
            stop = target = None
        if entry_slot not in session:
            skips["missing_entry_bar"] += 1
            continue
        if grid.idx[entry_slot] <= busy_until:
            skips["open_position"] += 1
            continue
        eb = session[entry_slot]
        if eb.jump:
            skips["jump"] += 1
            continue
        if mode == "random":
            stop_d, target_d = abs(eb.o - stop), abs(target - eb.o)
            direction = rng.choice((1, -1))
            stop = eb.o - direction * stop_d
            target = eb.o + direction * target_d
        if stop is not None and ((direction == 1 and (eb.o >= target or eb.o <= stop)) or
                                 (direction == -1 and (eb.o <= target or eb.o >= stop))):
            skips["gap_beyond_level"] += 1
            continue
        entry = fill(eb.o, direction == 1, cost["ticks"])
        if stop is not None:
            if (direction == 1 and (entry >= target or entry <= stop)) or (direction == -1 and (entry <= target or entry >= stop)):
                skips["entry_beyond_level"] += 1
                continue
            res = crt_exit(grid, session, entry_slot, direction, stop, target, hold)
        else:
            slots = grid.hold_slots(entry_slot, hold)
            res = None if (slots is None or not clean(session, slots)) else (session[slots[-1]].c, "time", slots[-1])
        if res is None:
            skips["missing_bar_while_holding"] += 1
            continue
        exit_ref, reason, exit_slot = res
        exit_ = fill(exit_ref, direction == -1, cost["ticks"])
        trades.append({"td": eb.td, "entry_time": eb.ts, "exit_time": session[exit_slot].ts, "dir": direction,
                       "entry_ref": eb.o, "entry": entry, "stop": stop, "target": target, "exit_ref": exit_ref,
                       "exit": exit_, "reason": reason, "gross": direction * (exit_ref - eb.o) * MULT,
                       "net": direction * (exit_ - entry) * MULT - 2 * cost["fee"]})
        busy_until = grid.idx[exit_slot]
    return trades, skips


# ----------------------------------------------------------------------------- stats
def summarize(trades):
    nets = [t["net"] for t in trades]
    n = len(nets)
    if n == 0:
        return {"n": 0}
    mean = statistics.fmean(nets)
    sd = statistics.stdev(nets) if n > 1 else float("nan")
    t = mean / (sd / math.sqrt(n)) if n > 1 and sd > 0 else float("nan")
    peak = run = dd = 0.0
    for x in nets:
        run += x
        peak = max(peak, run)
        dd = max(dd, peak - run)
    top5 = sum(sorted(nets, reverse=True)[:5])
    return {"n": n, "sum_net": round(sum(nets), 2), "sum_gross": round(sum(t_["gross"] for t_ in trades), 2),
            "mean_net": round(mean, 3), "sd": round(sd, 2), "t": round(t, 2),
            "win_rate": round(sum(1 for x in nets if x > 0) / n, 3), "max_dd_realised": round(dd, 2),
            "net_without_top5": round(sum(nets) - top5, 2),
            "by_year": {y: round(sum(t_["net"] for t_ in trades if t_["td"].year == y), 2)
                        for y in sorted({t_["td"].year for t_ in trades})}}


def ols_t(xs, ys):
    n = len(xs)
    if n < 3:
        return None, None, n
    mx, my = statistics.fmean(xs), statistics.fmean(ys)
    sxx = sum((x - mx) ** 2 for x in xs)
    if sxx == 0:
        return None, None, n
    b = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sxx
    a = my - b * mx
    se = math.sqrt(sum((y - a - b * x) ** 2 for x, y in zip(xs, ys)) / (n - 2) / sxx)
    return round(b, 5), (round(b / se, 2) if se > 0 else None), n


def write_trades(path: Path, trades):
    if not trades:
        path.write_text("")
        return
    keys = list(trades[0].keys())
    with path.open("w", newline="") as fh:
        w = csv.writer(fh)
        w.writerow(keys)
        for t in trades:
            w.writerow([t[k].isoformat() if isinstance(t[k], (dt.datetime, dt.date)) else t[k] for k in keys])


def mmss(mod: int) -> str:
    return f"{mod // 60:02d}{mod % 60:02d}"


# ----------------------------------------------------------------------------- main
def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", required=True)
    ap.add_argument("--stage", choices=STAGES, required=True)
    ap.add_argument("--resolution", type=int, choices=(60, 15), default=60, help="bar minutes")
    ap.add_argument("--arms", default="W1,W2,M1,M2,C1", help="comma list; eval must list survivors only")
    ap.add_argument("--out", default="research/edge-search/runs")
    ap.add_argument("--seeds", type=int, default=500)
    ap.add_argument("--jump-pct", type=float, default=0.5)
    ap.add_argument("--exclude-dates", default="", help="@file of YYYY-MM-DD trade dates to drop")
    args = ap.parse_args()

    grid = Grid(args.resolution)
    data = Path(args.data)
    sessions_all, dropped = load_bars(data, args.jump_pct, args.resolution, set(grid.slots))
    excl = set()
    if args.exclude_dates.startswith("@"):
        excl = {dt.date.fromisoformat(l.strip()) for l in Path(args.exclude_dates[1:]).read_text().splitlines() if l.strip()}
    lo, hi = STAGES[args.stage]
    sessions = {d: s for d, s in sessions_all.items() if lo <= d <= hi and d not in excl}
    days = sorted(sessions)
    arms = [a.strip() for a in args.arms.split(",") if a.strip()]
    stamp = dt.datetime.now(UTC).strftime("%Y%m%dT%H%M%SZ")
    out = Path(args.out) / f"{args.stage}_{args.resolution}m_{stamp}"
    out.mkdir(parents=True, exist_ok=False)
    try:
        commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    except Exception:
        commit = "unknown"

    # Arm definitions depend on resolution only where the pre-registration says so.
    w2_start = HM(8, 30) if args.resolution == 15 else HM(8)
    w2_minutes = (HM(16, 45) - w2_start) if args.resolution == 15 else 480
    w1_exit_minutes = 480
    report = {"stage": args.stage, "resolution_min": args.resolution, "trade_dates": len(days),
              "first": str(days[0]), "last": str(days[-1]), "excluded_dates": len(excl), "bars_dropped": dropped,
              "arms": {}, "controls": {}}
    md = [f"# Edge search, stage {args.stage}, {args.resolution}-minute bars", "",
          f"Data `{data.name}` sha256 `{sha256(data)}`; commit `{commit[:7]}`; {len(days)} trade dates {days[0]} to {days[-1]}; "
          f"excluded {len(excl)}; dropped {dropped}", ""]

    def run_window(name, start, minutes, direction):
        res = {}
        for cname, cost in COSTS.items():
            trades = [t for t in (window_trade(grid, sessions[d], start, minutes, direction, cost) for d in days) if t]
            res[cname] = summarize(trades)
            if cname == "base":
                write_trades(out / f"{name}_base_trades.csv", trades)
        res["skipped_days"] = len(days) - res["base"]["n"]
        return res

    if "W1" in arms:
        report["arms"]["W1_asia_long_1800_to_0200"] = run_window("W1", HM(18), w1_exit_minutes, 1)
    if "W2" in arms:
        report["arms"][f"W2_ny_short_{mmss(w2_start)}_to_{mmss((w2_start + w2_minutes) % 1440)}"] = run_window("W2", w2_start, w2_minutes, -1)
    if "F1" in arms and args.resolution == 15:
        report["arms"]["F1_pmfix_short_0945_to_1015"] = run_window("F1", HM(9, 45), 30, -1)
        report["controls"]["F1L_pmfix_long_0945_to_1015"] = run_window("F1L", HM(9, 45), 30, 1)["base"]

    def run_mom(name, sf, st, tf, hold_minutes, close_exit):
        res = {}
        for cname, cost in COSTS.items():
            trades = [t for t in (momentum_trade(grid, sessions[d], sf, st, tf, hold_minutes, close_exit, cost) for d in days) if t]
            res[cname] = summarize(trades)
            if cname == "base":
                write_trades(out / f"{name}_base_trades.csv", trades)
                b, tstat, n = ols_t([t["prior_ret"] for t in trades], [t["last_ret"] for t in trades])
                res["ols_slope"], res["ols_t"], res["ols_n"] = b, tstat, n
        return res

    if "M1" in arms:
        report["arms"]["M1_mom_1300_to_1400"] = run_mom("M1", HM(18), HM(13), HM(13), 60, False)
    if "M2" in arms:
        report["arms"]["M2_mom_1600_to_close"] = run_mom("M2", HM(18), HM(16), HM(16), 60, True)

    if "B1" in arms and args.resolution == 15:
        # Baltussen et al. (2021) pit-close spec: sign(13:00 open - previous session's 13:30 open),
        # trade 13:00 open -> 13:30 open. Previous session = previous trade date with that bar.
        res = {}
        prev_day = {days[i]: days[i - 1] for i in range(1, len(days))}
        for cname, cost in COSTS.items():
            trades = []
            for d in days:
                p = prev_day.get(d)
                if p is None:
                    continue
                s, ps = sessions[d], sessions[p]
                if HM(13, 30) not in ps or HM(13) not in s or HM(13, 30) not in s:
                    continue
                settle_proxy = ps[HM(13, 30)].o
                sig = s[HM(13)].o - settle_proxy
                if sig == 0 or s[HM(13)].jump or s[HM(13, 30)].jump:
                    continue
                direction = 1 if sig > 0 else -1
                entry_ref, exit_ref = s[HM(13)].o, s[HM(13, 30)].o
                entry = fill(entry_ref, direction == 1, cost["ticks"])
                exit_ = fill(exit_ref, direction == -1, cost["ticks"])
                trades.append({"td": d, "entry_time": s[HM(13)].ts, "exit_time": s[HM(13, 30)].ts, "dir": direction,
                               "signal": sig, "entry_ref": entry_ref, "exit_ref": exit_ref, "entry": entry, "exit": exit_,
                               "gross": direction * (exit_ref - entry_ref) * MULT,
                               "net": direction * (exit_ - entry) * MULT - 2 * cost["fee"],
                               "last_ret": (exit_ref - entry_ref) / entry_ref, "prior_ret": sig / settle_proxy})
            res[cname] = summarize(trades)
            if cname == "base":
                write_trades(out / "B1_base_trades.csv", trades)
                b, tstat, n = ols_t([t["prior_ret"] for t in trades], [t["last_ret"] for t in trades])
                res["ols_slope"], res["ols_t"], res["ols_n"] = b, tstat, n
                rng = random.Random(20261201)
                rand = []
                for _ in range(args.seeds):
                    tot = 0.0
                    for t in trades:
                        dd = rng.choice((1, -1))
                        e = fill(t["entry_ref"], dd == 1, cost["ticks"])
                        x = fill(t["exit_ref"], dd == -1, cost["ticks"])
                        tot += dd * (x - e) * MULT - 2 * cost["fee"]
                    rand.append(tot)
                rand.sort()
                actual = res["base"]["sum_net"] if res["base"].get("n") else 0.0
                report["controls"]["B1_random_sign"] = {"seeds": args.seeds, "p5": round(rand[int(0.05 * len(rand))], 2),
                                                        "p50": round(rand[len(rand) // 2], 2), "p95": round(rand[int(0.95 * len(rand))], 2),
                                                        "actual": actual, "actual_percentile": round(sum(1 for x in rand if x < actual) / len(rand), 3)}
        report["arms"]["B1_gc_intraday_momentum_1300_to_1330"] = res

    if "C1" in arms:
        res, skip_tot = {}, defaultdict(int)
        allcosts = dict(COSTS)
        for k, bps in CRT_EXTRA_BPS.items():
            allcosts[k] = {"fee": 0.25, "bps": bps}  # production $2.50/side on GC scaled to MGC
        for cname, cost in allcosts.items():
            trades = []
            for d in days:
                c = dict(cost)
                if "bps" in c:
                    ref = next(iter(sessions[d].values())).o
                    c["ticks"] = c["bps"] / 1e4 * ref / TICK
                tr, sk = crt_trades(grid, sessions[d], c)
                trades += tr
                if cname == "base":
                    for k, v in sk.items():
                        skip_tot[k] += v
            res[cname] = summarize(trades)
            res[cname]["exits"] = {r: sum(1 for t in trades if t["reason"] == r) for r in ("stop", "target", "time")}
            res[cname]["long_net"] = round(sum(t["net"] for t in trades if t["dir"] == 1), 2)
            res[cname]["short_net"] = round(sum(t["net"] for t in trades if t["dir"] == -1), 2)
            if cname == "base":
                write_trades(out / "C1_base_trades.csv", trades)
        res["skips_base"] = dict(skip_tot)
        report["arms"]["C1_crt"] = res
        for mode in ("long", "short"):
            trades = []
            for d in days:
                tr, _ = crt_trades(grid, sessions[d], COSTS["base"], mode=mode)
                trades += tr
            report["controls"][f"C1_clock_{mode}"] = summarize(trades)
        rng = random.Random(20261201)
        rand = []
        for _ in range(args.seeds):
            tot = 0.0
            for d in days:
                tr, _ = crt_trades(grid, sessions[d], COSTS["base"], rng=rng, mode="random")
                tot += sum(t["net"] for t in tr)
            rand.append(tot)
        rand.sort()
        actual = report["arms"]["C1_crt"]["base"].get("sum_net", 0.0)
        report["controls"]["C1_random_direction"] = {
            "seeds": args.seeds, "p5": round(rand[int(0.05 * len(rand))], 2), "p50": round(rand[len(rand) // 2], 2),
            "p95": round(rand[int(0.95 * len(rand))], 2), "actual": actual,
            "actual_percentile": round(sum(1 for x in rand if x < actual) / len(rand), 3)}

    if args.stage.startswith("dev") and args.resolution == 60:
        table = []
        for s in grid.slots[:-1]:
            rets = []
            nxt = grid.slots[grid.idx[s] + 1]
            for d in days:
                ss = sessions[d]
                if s in ss and nxt in ss and not ss[nxt].jump:
                    rets.append((ss[nxt].o - ss[s].o) * MULT)
            if len(rets) > 2:
                m = statistics.fmean(rets)
                sd = statistics.stdev(rets)
                table.append({"slot_et": mmss(s), "n": len(rets), "mean_usd_long": round(m, 3), "t": round(m / (sd / math.sqrt(len(rets))), 2)})
        report["controls"]["hour_of_day_table"] = table
        anchors = []
        for s in grid.slots:
            if grid.window(s, grid.bars(480)) is None:
                continue
            for direction in (1, -1):
                trades = [t for t in (window_trade(grid, sessions[d], s, 480, direction, COSTS["base"]) for d in days) if t]
                sm = summarize(trades)
                anchors.append({"start_et": mmss(s), "dir": direction, **{k: sm.get(k) for k in ("n", "sum_net", "mean_net", "t")}})
        anchors.sort(key=lambda a: -(a["sum_net"] if a["sum_net"] is not None else -1e9))
        for rank, a in enumerate(anchors, 1):
            a["rank"] = rank
        report["controls"]["exhaustive_8h_anchors"] = anchors

    if any(a in arms for a in ("W1", "W2")):
        rng = random.Random(20261201)
        totals = []
        starts = [s for s in grid.slots if grid.window(s, grid.bars(480)) is not None]
        for _ in range(args.seeds):
            tot = 0.0
            for d in days:
                t = window_trade(grid, sessions[d], rng.choice(starts), 480, rng.choice((1, -1)), COSTS["base"])
                if t:
                    tot += t["net"]
            totals.append(tot)
        totals.sort()
        ctrl = {"seeds": args.seeds, "p5": round(totals[int(0.05 * len(totals))], 2), "p50": round(totals[len(totals) // 2], 2),
                "p95": round(totals[int(0.95 * len(totals))], 2)}
        for key in list(report["arms"]):
            if key.startswith(("W1", "W2")):
                actual = report["arms"][key]["base"].get("sum_net", 0.0)
                ctrl[key] = {"actual": actual, "percentile": round(sum(1 for x in totals if x < actual) / len(totals), 3)}
        report["controls"]["random_daily_anchor"] = ctrl

    first_s = sessions[days[0]]
    first_open = first_s[min(first_s, key=lambda s: grid.idx[s])].o
    last_s = sessions[days[-1]]
    last_open = last_s[max(last_s, key=lambda s: grid.idx[s])].o
    report["controls"]["buy_and_hold_1mgc"] = {"from": first_open, "to": last_open, "pnl": round((last_open - first_open) * MULT, 2)}

    manifest = {"stage": args.stage, "resolution_min": args.resolution, "data": str(data), "data_sha256": sha256(data),
                "commit": commit, "command": " ".join(sys.argv), "generated_utc": stamp, "arms": arms, "costs": COSTS,
                "stage_dates": [str(lo), str(hi)], "jump_pct": args.jump_pct, "seeds": args.seeds, "excluded_dates": len(excl)}
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2))
    (out / "summary.json").write_text(json.dumps(report, indent=2, default=str))

    def row(name, s):
        if not s or s.get("n", 0) == 0:
            return f"| {name} | 0 | | | | | | |"
        return (f"| {name} | {s['n']} | {s['sum_net']} | {s['mean_net']} | {s['t']} | {s['win_rate']} | "
                f"{s['net_without_top5']} | {s['max_dd_realised']} |")

    md += ["| Arm / cost | n | sum net $ | mean $ | t | win | net w/o top5 | max DD |", "| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |"]
    for name, res in report["arms"].items():
        for cname in ("base", "stress", "crt2bps", "crt10bps"):
            if cname in res:
                md.append(row(f"{name} [{cname}]", res[cname]))
    md += ["", "## Controls", ""]
    for name, s in report["controls"].items():
        if isinstance(s, dict) and "n" in s:
            md.append(row(name, s))
        else:
            md.append(f"- **{name}**: `{json.dumps(s, default=str)[:900]}`")
    (out / "summary.md").write_text("\n".join(md) + "\n")
    print("\n".join(md))
    print(f"\nwritten: {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
