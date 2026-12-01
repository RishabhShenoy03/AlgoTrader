#!/usr/bin/env python3
"""Pre-registered edge search on hourly GC bars (see docs/research/2026-12-01/EDGE_SEARCH_PREREG.md).

Arms: W1 Asia long, W2 NY short, M1/M2 intraday momentum, C1 CRT at 1-hour resolution,
plus the declared controls. Every run writes a manifest with the input hash, git commit and
command. Nothing here connects to a broker.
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
SESSION_HOURS = list(range(18, 24)) + list(range(0, 17))  # bar-start hours, 23 slots
SLOT = {h: i for i, h in enumerate(SESSION_HOURS)}
MULT = 10.0          # 1 MGC
TICK = 0.1
TICK_USD = MULT * TICK

STAGES = {
    "dev": (dt.date(2024, 7, 15), dt.date(2025, 9, 30)),
    "eval": (dt.date(2025, 10, 1), dt.date(2026, 11, 27)),
}
COSTS = {
    "base": {"fee": 0.96, "ticks": 1.0},
    "stress": {"fee": 1.20, "ticks": 3.0},
}
CRT_EXTRA_BPS = {"crt2bps": 2.0, "crt10bps": 10.0}


# ----------------------------------------------------------------------------- data
class Bar:
    __slots__ = ("ts", "et", "td", "hour", "o", "h", "l", "c", "jump")

    def __init__(self, ts, o, h, l, c):
        self.ts = ts
        self.et = ts.astimezone(ET)
        self.td = (self.et + dt.timedelta(hours=6)).date()
        self.hour = self.et.hour
        self.o, self.h, self.l, self.c = o, h, l, c
        self.jump = False


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def load_bars(path: Path, jump_pct: float):
    bars, dropped = [], defaultdict(int)
    with path.open() as fh:
        for row in csv.DictReader(fh):
            ts = dt.datetime.strptime(row["date"], "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)
            if ts.minute != 0 or ts.second != 0:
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
    # Intra-session jump flag: open vs previous bar close within the same trade date.
    for prev, cur in zip(uniq, uniq[1:]):
        if cur.td == prev.td and abs(cur.o / prev.c - 1.0) * 100.0 > jump_pct:
            cur.jump = True
            dropped["jump_flagged"] += 1
    sessions = defaultdict(dict)
    for b in uniq:
        if b.hour in SLOT:
            sessions[b.td][b.hour] = b
        else:
            dropped["hour_17"] += 1  # 17:00 bar should not exist; count if it does
    return sessions, dict(dropped)


# ----------------------------------------------------------------------------- costs
def round_adverse(price: float, buy: bool) -> float:
    units = price / TICK
    return (math.ceil(units - 1e-9) if buy else math.floor(units + 1e-9)) * TICK


def fill(price: float, side_buy: bool, ticks: float) -> float:
    slipped = price + (ticks * TICK if side_buy else -ticks * TICK)
    return round_adverse(slipped, side_buy)


def window_hours(start_hour: int, length: int):
    i = SLOT[start_hour]
    if i + length > len(SESSION_HOURS) - 1:
        return None  # exit bar must exist inside the session
    return SESSION_HOURS[i:i + length + 1]


def clean_window(session: dict, hours) -> bool:
    if any(h not in session for h in hours):
        return False
    return not any(session[h].jump for h in hours[1:])


# ----------------------------------------------------------------------------- arms
def window_trade(session, start_hour, length, direction, cost):
    hours = window_hours(start_hour, length)
    if hours is None or not clean_window(session, hours):
        return None
    entry_ref, exit_ref = session[hours[0]].o, session[hours[-1]].o
    buy_first = direction == 1
    entry = fill(entry_ref, buy_first, cost["ticks"])
    exit_ = fill(exit_ref, not buy_first, cost["ticks"])
    gross = direction * (exit_ref - entry_ref) * MULT
    net = direction * (exit_ - entry) * MULT - 2 * cost["fee"]
    return {"td": session[hours[0]].td, "entry_time": session[hours[0]].ts, "exit_time": session[hours[-1]].ts,
            "dir": direction, "entry_ref": entry_ref, "exit_ref": exit_ref, "entry": entry, "exit": exit_,
            "gross": gross, "net": net}


def momentum_trade(session, signal_from, signal_to, trade_from, exit_at_close, cost):
    need = [signal_from, signal_to, trade_from]
    if any(h not in session for h in need):
        return None
    sig = session[signal_to].o - session[signal_from].o
    if sig == 0:
        return None
    direction = 1 if sig > 0 else -1
    if exit_at_close:
        hours = [trade_from]
        exit_ref = session[trade_from].c
    else:
        hours = window_hours(trade_from, 1)
        if hours is None or not clean_window(session, hours):
            return None
        exit_ref = session[hours[-1]].o
    if session[trade_from].jump:
        return None
    entry_ref = session[trade_from].o
    entry = fill(entry_ref, direction == 1, cost["ticks"])
    exit_ = fill(exit_ref, direction == -1, cost["ticks"])
    return {"td": session[trade_from].td, "entry_time": session[trade_from].ts, "exit_time": session[hours[-1]].ts,
            "dir": direction, "signal": sig, "entry_ref": entry_ref, "exit_ref": exit_ref, "entry": entry,
            "exit": exit_, "gross": direction * (exit_ref - entry_ref) * MULT,
            "net": direction * (exit_ - entry) * MULT - 2 * cost["fee"],
            "last_hour_ret": (exit_ref - entry_ref) / entry_ref, "prior_ret": sig / session[signal_from].o}


CRT_BUCKETS = [18, 22, 2, 6, 10]  # candle start hours, 4 bars each


def crt_candles(session):
    out = []
    for start in CRT_BUCKETS:
        hours = window_hours(start, 3)
        if hours is None or any(h not in session for h in hours):
            out.append(None)
            continue
        bs = [session[h] for h in hours]
        out.append({"start": start, "end_hour": hours[-1], "o": bs[0].o, "c": bs[-1].c,
                    "h": max(b.h for b in bs), "l": min(b.l for b in bs)})
    return out


def crt_exit(session, entry_hour, direction, entry_fill, stop, target, max_bars, ticks):
    """Walk bars from the entry bar; returns (exit_ref, reason, exit_hour) or None if a bar is missing."""
    hours = window_hours(entry_hour, max_bars - 1)
    if hours is None:
        return None
    if any(h not in session for h in hours):
        return None
    for i, h in enumerate(hours):
        b = session[h]
        if i > 0 and b.jump:
            return None
        stop_hit = b.l <= stop if direction == 1 else b.h >= stop
        target_hit = b.h >= target if direction == 1 else b.l <= target
        gap = (direction == 1 and b.o < stop) or (direction == -1 and b.o > stop)
        if stop_hit:
            return (b.o if gap else stop), "stop", h
        if target_hit:
            return target, "target", h
        if i == len(hours) - 1:
            return b.c, "time", h
    return None


def crt_trades(session, cost, rng=None, mode="signal"):
    """mode: signal (C1), long, short (clock controls, no stop/target), random (mirrored levels)."""
    candles = crt_candles(session)
    trades, skips = [], defaultdict(int)
    busy_until = -1  # slot index
    for i in range(len(CRT_BUCKETS) - 1):
        rng_c, sw = candles[i], candles[i + 1]
        if rng_c is None or sw is None:
            skips["incomplete_candle"] += 1
            continue
        entry_hour_idx = SLOT[sw["end_hour"]] + 1
        if entry_hour_idx >= len(SESSION_HOURS):
            skips["session_end"] += 1
            continue
        entry_hour = SESSION_HOURS[entry_hour_idx]
        if window_hours(entry_hour, 3) is None:
            skips["session_end"] += 1
            continue
        swept_low, swept_high = sw["l"] < rng_c["l"], sw["h"] > rng_c["h"]
        inside = rng_c["l"] < sw["c"] < rng_c["h"]
        if mode == "signal" or mode == "random":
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
        if entry_hour not in session:
            skips["missing_entry_bar"] += 1
            continue
        if SLOT[entry_hour] <= busy_until:
            skips["open_position"] += 1
            continue
        eb = session[entry_hour]
        if eb.jump:
            skips["jump"] += 1
            continue
        if mode == "random":
            stop_d, target_d = abs(eb.o - stop), abs(target - eb.o)
            direction = rng.choice((1, -1))
            stop = eb.o - direction * stop_d
            target = eb.o + direction * target_d
        if stop is not None:
            if (direction == 1 and (eb.o >= target or eb.o <= stop)) or (direction == -1 and (eb.o <= target or eb.o >= stop)):
                skips["gap_beyond_level"] += 1
                continue
        entry = fill(eb.o, direction == 1, cost["ticks"])
        if stop is not None:
            if (direction == 1 and (entry >= target or entry <= stop)) or (direction == -1 and (entry <= target or entry >= stop)):
                skips["entry_beyond_level"] += 1
                continue
            res = crt_exit(session, entry_hour, direction, entry, stop, target, 4, cost["ticks"])
        else:
            hours = window_hours(entry_hour, 3)
            res = None if not clean_window(session, hours) else (session[hours[-1]].c, "time", hours[-1])
        if res is None:
            skips["missing_bar_while_holding"] += 1
            continue
        exit_ref, reason, exit_hour = res
        exit_ = fill(exit_ref, direction == -1, cost["ticks"])
        trades.append({"td": eb.td, "entry_time": eb.ts, "exit_time": session[exit_hour].ts, "dir": direction,
                       "entry_ref": eb.o, "entry": entry, "stop": stop, "target": target, "exit_ref": exit_ref,
                       "exit": exit_, "reason": reason, "gross": direction * (exit_ref - eb.o) * MULT,
                       "net": direction * (exit_ - entry) * MULT - 2 * cost["fee"]})
        busy_until = SLOT[exit_hour]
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
    peak = run = 0.0
    dd = 0.0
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
        return float("nan"), float("nan"), n
    mx, my = statistics.fmean(xs), statistics.fmean(ys)
    sxx = sum((x - mx) ** 2 for x in xs)
    if sxx == 0:
        return float("nan"), float("nan"), n
    b = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sxx
    a = my - b * mx
    resid = [y - a - b * x for x, y in zip(xs, ys)]
    se = math.sqrt(sum(r * r for r in resid) / (n - 2) / sxx)
    return b, b / se if se > 0 else float("nan"), n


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


# ----------------------------------------------------------------------------- main
def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", required=True)
    ap.add_argument("--stage", choices=STAGES, required=True)
    ap.add_argument("--arms", default="W1,W2,M1,M2,C1", help="comma list; eval must list survivors only")
    ap.add_argument("--out", default="research/edge-search/runs")
    ap.add_argument("--seeds", type=int, default=500)
    ap.add_argument("--jump-pct", type=float, default=0.5)
    args = ap.parse_args()

    data = Path(args.data)
    sessions_all, dropped = load_bars(data, args.jump_pct)
    lo, hi = STAGES[args.stage]
    sessions = {d: s for d, s in sessions_all.items() if lo <= d <= hi}
    days = sorted(sessions)
    arms = [a.strip() for a in args.arms.split(",") if a.strip()]
    stamp = dt.datetime.now(UTC).strftime("%Y%m%dT%H%M%SZ")
    out = Path(args.out) / f"{args.stage}_{stamp}"
    out.mkdir(parents=True, exist_ok=False)
    try:
        commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    except Exception:
        commit = "unknown"

    report = {"stage": args.stage, "trade_dates": len(days), "first": str(days[0]), "last": str(days[-1]),
              "bars_dropped": dropped, "arms": {}, "controls": {}}
    md = [f"# Edge search, stage {args.stage}", "", f"Data `{data.name}` sha256 `{sha256(data)}`; commit `{commit[:7]}`; "
          f"{len(days)} trade dates {days[0]} to {days[-1]}; dropped {dropped}", ""]

    def run_window(name, start, length, direction):
        res = {}
        for cname, cost in COSTS.items():
            trades = [t for t in (window_trade(sessions[d], start, length, direction, cost) for d in days) if t]
            res[cname] = summarize(trades)
            if cname == "base":
                write_trades(out / f"{name}_base_trades.csv", trades)
        res["skipped_days"] = len(days) - res["base"]["n"]
        return res

    if "W1" in arms:
        report["arms"]["W1_asia_long_18_to_02"] = run_window("W1", 18, 8, 1)
    if "W2" in arms:
        report["arms"]["W2_ny_short_08_to_16"] = run_window("W2", 8, 8, -1)

    def run_mom(name, sf, st, tf, close_exit):
        res = {}
        for cname, cost in COSTS.items():
            trades = [t for t in (momentum_trade(sessions[d], sf, st, tf, close_exit, cost) for d in days) if t]
            res[cname] = summarize(trades)
            if cname == "base":
                write_trades(out / f"{name}_base_trades.csv", trades)
                b, tstat, n = ols_t([t["prior_ret"] for t in trades], [t["last_hour_ret"] for t in trades])
                res["ols_slope"], res["ols_t"], res["ols_n"] = (round(b, 5) if b == b else None), (round(tstat, 2) if tstat == tstat else None), n
        return res

    if "M1" in arms:
        report["arms"]["M1_mom_13_to_14"] = run_mom("M1", 18, 13, 13, False)
    if "M2" in arms:
        report["arms"]["M2_mom_16_to_close"] = run_mom("M2", 18, 16, 16, True)

    if "C1" in arms:
        res, skip_tot = {}, defaultdict(int)
        allcosts = dict(COSTS)
        for k, bps in CRT_EXTRA_BPS.items():
            # bps of a representative price are converted to ticks per trade at run time below
            allcosts[k] = {"fee": 2.50 / 10.0, "bps": bps}  # production fee $2.50/side on GC = $0.25 on MGC scale
        for cname, cost in allcosts.items():
            trades = []
            for d in days:
                c = dict(cost)
                if "bps" in c:
                    ref = next(iter(sessions[d].values())).o
                    c["ticks"] = c["bps"] / 1e4 * ref / TICK
                tr, sk = crt_trades(sessions[d], c)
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
        report["arms"]["C1_crt_1h"] = res
        # controls
        for mode in ("long", "short"):
            trades = []
            for d in days:
                tr, _ = crt_trades(sessions[d], COSTS["base"], mode=mode)
                trades += tr
            report["controls"][f"C1_clock_{mode}"] = summarize(trades)
        rng = random.Random(20261201)
        rand = []
        for _ in range(args.seeds):
            tot = 0.0
            for d in days:
                tr, _ = crt_trades(sessions[d], COSTS["base"], rng=rng, mode="random")
                tot += sum(t["net"] for t in tr)
            rand.append(tot)
        rand.sort()
        actual = report["arms"]["C1_crt_1h"]["base"].get("sum_net", 0.0)
        pct = sum(1 for x in rand if x < actual) / len(rand)
        report["controls"]["C1_random_direction"] = {"seeds": args.seeds, "p5": round(rand[int(0.05 * len(rand))], 2),
                                                     "p50": round(rand[len(rand) // 2], 2), "p95": round(rand[int(0.95 * len(rand))], 2),
                                                     "actual": actual, "actual_percentile": round(pct, 3)}

    # Controls for windows
    if args.stage == "dev":
        table = []
        for h in SESSION_HOURS[:-1]:
            rets = []
            for d in days:
                s = sessions[d]
                nxt = SESSION_HOURS[SLOT[h] + 1]
                if h in s and nxt in s and not s[nxt].jump:
                    rets.append((s[nxt].o - s[h].o) * MULT)
            if len(rets) > 2:
                m = statistics.fmean(rets)
                sd = statistics.stdev(rets)
                table.append({"hour_et": h, "n": len(rets), "mean_usd_long": round(m, 3), "t": round(m / (sd / math.sqrt(len(rets))), 2)})
        report["controls"]["hour_of_day_table"] = table
        with (out / "hour_table.csv").open("w", newline="") as fh:
            w = csv.DictWriter(fh, fieldnames=["hour_et", "n", "mean_usd_long", "t"])
            w.writeheader()
            w.writerows(table)
        anchors = []
        for h in SESSION_HOURS:
            if window_hours(h, 8) is None:
                continue
            for direction in (1, -1):
                trades = [t for t in (window_trade(sessions[d], h, 8, direction, COSTS["base"]) for d in days) if t]
                s = summarize(trades)
                anchors.append({"start_et": h, "dir": direction, **{k: s.get(k) for k in ("n", "sum_net", "mean_net", "t")}})
        anchors.sort(key=lambda a: -(a["sum_net"] or -1e9))
        for rank, a in enumerate(anchors, 1):
            a["rank"] = rank
        report["controls"]["exhaustive_8h_anchors"] = anchors
        with (out / "anchors.csv").open("w", newline="") as fh:
            w = csv.DictWriter(fh, fieldnames=list(anchors[0].keys()))
            w.writeheader()
            w.writerows(anchors)

    if any(a in arms for a in ("W1", "W2")):
        rng = random.Random(20261201)
        totals = []
        starts = [h for h in SESSION_HOURS if window_hours(h, 8) is not None]
        for _ in range(args.seeds):
            tot = 0.0
            for d in days:
                t = window_trade(sessions[d], rng.choice(starts), 8, rng.choice((1, -1)), COSTS["base"])
                if t:
                    tot += t["net"]
            totals.append(tot)
        totals.sort()
        ctrl = {"seeds": args.seeds, "p5": round(totals[int(0.05 * len(totals))], 2), "p50": round(totals[len(totals) // 2], 2),
                "p95": round(totals[int(0.95 * len(totals))], 2)}
        for key in ("W1_asia_long_18_to_02", "W2_ny_short_08_to_16"):
            if key in report["arms"]:
                actual = report["arms"][key]["base"].get("sum_net", 0.0)
                ctrl[key] = {"actual": actual, "percentile": round(sum(1 for x in totals if x < actual) / len(totals), 3)}
        report["controls"]["random_daily_anchor"] = ctrl

    # buy and hold
    first_open = sessions[days[0]][SESSION_HOURS[0]].o if SESSION_HOURS[0] in sessions[days[0]] else next(iter(sessions[days[0]].values())).o
    last_s = sessions[days[-1]]
    last_open = last_s[max(last_s, key=lambda h: SLOT[h])].o
    report["controls"]["buy_and_hold_1mgc"] = {"from": first_open, "to": last_open, "pnl": round((last_open - first_open) * MULT, 2)}

    # manifest + markdown
    manifest = {"stage": args.stage, "data": str(data), "data_sha256": sha256(data), "commit": commit,
                "command": " ".join(sys.argv), "generated_utc": stamp, "arms": arms, "costs": COSTS,
                "stage_dates": [str(lo), str(hi)], "jump_pct": args.jump_pct, "seeds": args.seeds}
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
