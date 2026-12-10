#!/usr/bin/env python3
"""Verify the MNQ bars pulled from IBKR against CME's published session rules.

Independent schedule (not inferred from the bars):
  * CME Globex equity index: Sunday 17:00 CT - Friday 16:00 CT, with a 60 minute
    break each day at 16:00 CT.  Source: CME Group holiday/trading-hours page
    (https://www.cmegroup.com/trading-hours, retrieved 2026-12-09), corroborated by
    IBKR reqContractDetails tradingHours (17:00-16:00 US/Central) and by
    https://support.ninjatrader.com/s/article/2026-Holiday-Trading-Hours.
  * Thanksgiving 2026: Thu 2026-11-26 halts at 12:00 CT, reopens 17:00 CT;
    Fri 2026-11-27 closes early at 12:15 CT.  Sources as above (CME holiday
    schedule 26-28 Nov 2026; NinjaTrader and LP Futures summaries of it).

Run:  python3 verify_mnq.py            (writes verification.json + verification.md)
"""
import csv
import datetime as dt
import hashlib
import json
import os
import sys
from collections import defaultdict
from zoneinfo import ZoneInfo

CT = ZoneInfo("America/Chicago")
UTC = dt.timezone.utc
ROOT = os.path.dirname(os.path.abspath(__file__))

# Trade date -> (open CT, close CT) exceptions to the standard session.
EXCEPTIONS = {
    dt.date(2026, 11, 26): ("prev 17:00", "12:00"),   # Thanksgiving halt
    dt.date(2026, 11, 27): ("prev 17:00", "12:15"),   # day after, early close
}
HOLIDAYS = set()  # none in this window; equity index trades a shortened day


def session_bounds(trade_date):
    """UTC open/close for a CME equity-index trade date, plus a label."""
    if trade_date in HOLIDAYS or trade_date.weekday() >= 5:
        return None
    if trade_date in EXCEPTIONS:
        _, close_s = EXCEPTIONS[trade_date]
        h, m = map(int, close_s.split(":"))
        open_dt = dt.datetime.combine(trade_date - dt.timedelta(days=1), dt.time(17, 0), CT)
        close_dt = dt.datetime.combine(trade_date, dt.time(h, m), CT)
        return open_dt.astimezone(UTC), close_dt.astimezone(UTC), close_s + " CT early close"
    # Standard: opens 17:00 CT the previous calendar day (Sunday for Monday).
    # The session opens at 17:00 CT the previous calendar day, including Sunday
    # for a Monday trade date. Weekends have no session of their own.
    prev = trade_date - dt.timedelta(days=1)
    open_dt = dt.datetime.combine(prev, dt.time(17, 0), CT)
    close_dt = dt.datetime.combine(trade_date, dt.time(16, 0), CT)
    return open_dt.astimezone(UTC), close_dt.astimezone(UTC), "regular"


def expected_minutes(trade_date):
    b = session_bounds(trade_date)
    if not b:
        return set()
    start, end, _ = b
    out = set()
    t = start
    while t < end:
        # 60 minute maintenance break 16:00-17:00 CT
        if not (t.astimezone(CT).hour == 16):
            out.add(int(t.timestamp()))
        t += dt.timedelta(minutes=1)
    return out


def load(path):
    with open(path, newline="") as f:
        return list(csv.DictReader(f))


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def parse(ts):
    return dt.datetime.strptime(ts, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)


def trade_date_of(t):
    """CME trade date: the session that started at 17:00 CT the day before."""
    local = t.astimezone(CT)
    d = local.date()
    return d + dt.timedelta(days=1) if local.hour >= 17 else d


def liquidity(path):
    rows = load(path)
    vol = [float(r.get("volume") or 0) for r in rows]
    flat = sum(1 for r in rows if r["open"] == r["high"] == r["low"] == r["close"])
    zero = sum(1 for v in vol if v == 0)
    sv = sorted(vol)
    return {
        "bars": len(rows),
        "zero_volume_bars": zero,
        "zero_volume_pct": round(100.0 * zero / len(rows), 2),
        "flat_bars": flat,
        "flat_pct": round(100.0 * flat / len(rows), 2),
        "median_volume": sv[len(sv) // 2],
        "total_volume": sum(vol),
    }


def check_bars(path, step_minutes):
    rows = load(path)
    stamps = [parse(r["date"]) for r in rows]
    epochs = [int(s.timestamp()) for s in stamps]
    result = {
        "path": os.path.relpath(path, ROOT),
        "bars": len(rows),
        "sha256": sha256(path),
        "bytes": os.path.getsize(path),
        "first": rows[0]["date"],
        "last": rows[-1]["date"],
        "duplicates": len(epochs) - len(set(epochs)),
        "out_of_order": sum(1 for a, b in zip(epochs, epochs[1:]) if b <= a),
        "sessions": {},
        "missing_total": 0,
        "unexpected_total": 0,
        "bars_on_weekend": 0,
    }
    by_session = defaultdict(set)
    for e, s in zip(epochs, stamps):
        by_session[trade_date_of(s)].add(e)
        if s.astimezone(CT).weekday() >= 5 and s.astimezone(CT).hour < 17:
            result["bars_on_weekend"] += 1

    for d in sorted(by_session):
        exp = expected_minutes(d)
        if step_minutes == 5:
            exp = {e for e in exp if dt.datetime.fromtimestamp(e, UTC).minute % 5 == 0}
        got = by_session[d]
        if not exp:
            result["sessions"][str(d)] = {"expected": 0, "got": len(got), "note": "not a trading day"}
            continue
        missing = exp - got
        extra = got - exp
        b = session_bounds(d)
        result["sessions"][str(d)] = {
            "expected": len(exp),
            "got": len(got),
            "missing": len(missing),
            "unexpected": len(extra),
            "first_utc": dt.datetime.fromtimestamp(min(got), UTC).strftime("%Y-%m-%dT%H:%M:%SZ"),
            "last_utc": dt.datetime.fromtimestamp(max(got), UTC).strftime("%Y-%m-%dT%H:%M:%SZ"),
            "label": b[2] if b else "unexpected", 
            "complete": len(missing) == 0 and len(extra) == 0,
        }
        result["missing_total"] += len(missing)
        result["unexpected_total"] += len(extra)
    return result


def compare_1min_5min(one_min, five_min):
    """Aggregate 1-minute bars into 5-minute buckets and compare OHLC."""
    buckets = defaultdict(list)
    for r in load(one_min):
        e = int(parse(r["date"]).timestamp())
        buckets[e - e % 300].append(r)
    five = {int(parse(r["date"]).timestamp()): r for r in load(five_min)}
    common = sorted(set(buckets) & set(five))
    mismatched = []
    for k in common:
        b = five[k]
        grp = buckets[k]
        o = float(grp[0]["open"]); c = float(grp[-1]["close"])
        hi = max(float(x["high"]) for x in grp); lo = min(float(x["low"]) for x in grp)
        if (abs(o - float(b["open"])) > 1e-9 or abs(c - float(b["close"])) > 1e-9
                or abs(hi - float(b["high"])) > 1e-9 or abs(lo - float(b["low"])) > 1e-9):
            mismatched.append({
                "utc": dt.datetime.fromtimestamp(k, UTC).strftime("%Y-%m-%dT%H:%M:%SZ"),
                "one_min_ohlc": [o, hi, lo, c],
                "five_min_ohlc": [float(b["open"]), float(b["high"]), float(b["low"]), float(b["close"])],
            })
    return {
        "overlapping_5min_bars": len(common),
        "ohlc_mismatches": len(mismatched),
        "examples": mismatched[:5],
        "only_in_1min_buckets": len(set(buckets) - set(five)),
        "only_in_5min": len(set(five) - set(buckets)),
    }


def compare_contracts(a_path, b_path):
    a = {int(parse(r["date"]).timestamp()): float(r["close"]) for r in load(a_path)}
    b = {int(parse(r["date"]).timestamp()): float(r["close"]) for r in load(b_path)}
    common = sorted(set(a) & set(b))
    if not common:
        return {"common_minutes": 0}
    diffs = [b[k] - a[k] for k in common]
    same = sum(1 for d in diffs if abs(d) < 1e-9)
    return {
        "common_minutes": len(common),
        "identical_closes": same,
        "median_diff": sorted(diffs)[len(diffs) // 2],
        "min_diff": min(diffs),
        "max_diff": max(diffs),
    }


def main():
    # Primary samples: the FRONT month for the window (Dec-2026, 815824267).
    one = os.path.join(ROOT, "probe-1min-front", "bars.csv")
    five = os.path.join(ROOT, "probe-5min-front", "bars.csv")
    # Contrast: the deferred Mar-2027 contract over the same minutes.
    dec = os.path.join(ROOT, "probe-1min-30d", "bars.csv")
    for p in (one, five, dec):
        if not os.path.exists(p):
            sys.exit("missing input: " + p)

    report = {
        "generated_utc": dt.datetime.now(UTC).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "schedule_source": {
            "session": "CME Globex equity index: Sun 17:00 - Fri 16:00 CT, 60 min break at 16:00 CT",
            "urls": [
                "https://www.cmegroup.com/trading-hours",
                "https://support.ninjatrader.com/s/article/2026-Holiday-Trading-Hours",
            ],
            "retrieved": "2026-12-09",
            "thanksgiving_2026": "Thu 2026-11-26 halt 12:00 CT, reopen 17:00 CT; Fri 2026-11-27 close 12:15 CT",
            "dst": "America/Chicago; UTC-5 until 2026-11-01, UTC-6 after",
        },
        "one_min": check_bars(one, 1),
        "five_min": check_bars(five, 5),
        "cross_check_1min_vs_5min": compare_1min_5min(one, five),
        "contract_comparison_front_vs_deferred": compare_contracts(dec, one),
        "liquidity": {
            "front_1min": liquidity(one),
            "front_5min": liquidity(five),
            "deferred_1min": liquidity(dec),
            "deferred_5min": liquidity(os.path.join(ROOT, "probe-5min-6m", "bars.csv")),
        },
    }

    # Per-probe coverage summary (where does 1-minute history become complete?)
    probes = {}
    for name in sorted(os.listdir(ROOT)):
        p = os.path.join(ROOT, name, "bars.csv")
        if not os.path.isdir(os.path.join(ROOT, name)) or not os.path.exists(p):
            continue
        rows = load(p)
        if not rows:
            probes[name] = {"bars": 0}
            continue
        stamps = [parse(r["date"]) for r in rows]
        per = defaultdict(int)
        for s in stamps:
            per[trade_date_of(s)] += 1
        probes[name] = {
            "bars": len(rows),
            "first": rows[0]["date"],
            "last": rows[-1]["date"],
            "sessions": len(per),
            "bars_per_session_median": sorted(per.values())[len(per) // 2],
            "full_sessions": sum(1 for v in per.values() if v >= 1375),
        }
    report["probes"] = probes

    with open(os.path.join(ROOT, "verification.json"), "w") as f:
        json.dump(report, f, indent=2, sort_keys=True)

    lines = ["# MNQ data verification", "",
             f"Generated {report['generated_utc']} by `verify_mnq.py`.", "",
             "## 1-minute sample", ""]
    for k in ("bars", "first", "last", "duplicates", "out_of_order", "bars_on_weekend",
              "missing_total", "unexpected_total"):
        lines.append(f"- {k}: {report['one_min'][k]}")
    lines += ["", "## 5-minute sample", ""]
    for k in ("bars", "first", "last", "duplicates", "out_of_order", "bars_on_weekend",
              "missing_total", "unexpected_total"):
        lines.append(f"- {k}: {report['five_min'][k]}")
    lines += ["", "## Session detail (1-minute)", "",
              "| trade date | expected | got | missing | unexpected | first | last | note |",
              "| --- | ---: | ---: | ---: | ---: | --- | --- | --- |"]
    for d, v in report["one_min"]["sessions"].items():
        if v.get("expected", 0) == 0:
            lines.append(f"| {d} | 0 | {v['got']} | - | - | - | - | {v['note']} |")
            continue
        lines.append(f"| {d} | {v['expected']} | {v['got']} | {v['missing']} | {v['unexpected']} | "
                     f"{v['first_utc'][11:]} | {v['last_utc'][11:]} | {v['label']} |")
    x = report["cross_check_1min_vs_5min"]
    lines += ["", "## Cross-check: 1-minute aggregated to 5-minute", "",
              f"- overlapping 5-minute buckets: {x['overlapping_5min_bars']}",
              f"- OHLC mismatches: {x['ohlc_mismatches']}",
              f"- buckets only in 1-minute: {x['only_in_1min_buckets']}",
              f"- bars only in 5-minute: {x['only_in_5min']}"]
    lines += ["", "## Liquidity", "",
              "| series | bars | zero volume | flat OHLC | median volume | total volume |",
              "| --- | ---: | ---: | ---: | ---: | ---: |"]
    for k, l in report["liquidity"].items():
        lines.append(f"| {k} | {l['bars']} | {l['zero_volume_pct']}% | {l['flat_pct']}% | "
                     f"{l['median_volume']} | {l['total_volume']:.0f} |")
    c = report["contract_comparison_front_vs_deferred"]
    lines += ["", "## Contract specificity (front Dec-2026 vs deferred Mar-2027, same minutes)", "",
              f"- common minutes: {c['common_minutes']}",
              f"- identical closes: {c['identical_closes']}",
              f"- median close difference: {c.get('median_diff')}",
              f"- range: {c.get('min_diff')} .. {c.get('max_diff')}"]
    lines += ["", "## Probe coverage", "",
              "| probe | bars | first | last | sessions | median bars/session | full sessions |",
              "| --- | ---: | --- | --- | ---: | ---: | ---: |"]
    for k, v in probes.items():
        lines.append(f"| {k} | {v['bars']} | {v.get('first','-')} | {v.get('last','-')} | "
                     f"{v.get('sessions','-')} | {v.get('bars_per_session_median','-')} | {v.get('full_sessions','-')} |")
    # Session schedule artifact, independent of the bars.
    os.makedirs(os.path.join(ROOT, "schedule"), exist_ok=True)
    with open(os.path.join(ROOT, "schedule", "cme-equity-index-sessions.csv"), "w", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["trade_date", "open_utc", "close_utc", "label", "expected_1min_bars", "expected_5min_bars"])
        for d in sorted(report["one_min"]["sessions"]):
            date = dt.date.fromisoformat(d)
            b = session_bounds(date)
            if not b:
                continue
            exp = expected_minutes(date)
            w.writerow([d, b[0].strftime("%Y-%m-%dT%H:%M:%SZ"), b[1].strftime("%Y-%m-%dT%H:%M:%SZ"),
                        b[2], len(exp), len({e for e in exp if dt.datetime.fromtimestamp(e, UTC).minute % 5 == 0})])

    with open(os.path.join(ROOT, "verification.md"), "w") as f:
        f.write("\n".join(lines) + "\n")

    print("\n".join(lines[:40]))
    print("...")
    print(f"wrote verification.json and verification.md to {ROOT}")


if __name__ == "__main__":
    main()
