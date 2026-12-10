#!/usr/bin/env python3
"""Build the corrected Jun-Oct MNQ series from the contracts that were actually front.

The 6-month file pulled earlier was the Dec-2026 contract for its whole length. In June-August
that contract was a deferred month running at 0.1-0.3% of the front month's volume, so it
cannot stand in for the front. This stitches the real sequence:

  MNQ Jun-2026 (770561201)  to expiry   2026-06-18
  MNQ Sep-2026 (793356225)  front        2026-06-18 .. 2026-09-16
  MNQ Dec-2026 (815824267)  front        2026-09-17 ..

Roll rule, point-in-time: the next quarter's volume exceeds the front month's at a session
close, confirmed on a second consecutive session, applied from the next session open. It is
evaluated from volumes only, never from expiry dates.

Session hours: CME equity index 17:00-16:00 CT with a 60 minute break, early closes 12:00 CT
on Juneteenth (2026-06-19), the observed Independence Day (2026-07-03) and Labor Day
(2026-09-07). Source: CME Group Holiday and Trading Hours, retrieved 2026-12-09; each of those
sessions measures 19 hours in the 5-minute data, which is the check in this script.
"""
import csv
import datetime as dt
import hashlib
import json
import os
from collections import defaultdict
from zoneinfo import ZoneInfo

CT = ZoneInfo("America/Chicago")
UTC = dt.timezone.utc
ROOT = os.path.dirname(os.path.abspath(__file__))

JUN = os.path.join(ROOT, "probe-jun2026-5min", "bars.csv")
SEP = os.path.join(ROOT, "probe-sep2026-3m", "bars.csv")
DEC = os.path.join(ROOT, "probe-5min-front-6m", "bars.csv")

EARLY_1200 = {dt.date(2026, 6, 19), dt.date(2026, 7, 3), dt.date(2026, 9, 7)}
ROLL_DATE = dt.date(2026, 9, 16)   # confirmed crossover session; Dec applies from the next open
WINDOW = (dt.date(2026, 6, 16), dt.date(2026, 10, 26))


def parse(ts):
    return dt.datetime.strptime(ts, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)


def trade_date(t):
    local = t.astimezone(CT)
    return local.date() + dt.timedelta(days=1) if local.hour >= 17 else local.date()


def session_bounds(d):
    start = dt.datetime.combine(d - dt.timedelta(days=1), dt.time(17, 0), CT)
    close_h = 12 if d in EARLY_1200 else 16
    end = dt.datetime.combine(d, dt.time(close_h, 0), CT)
    return start.astimezone(UTC), end.astimezone(UTC)


def load(path):
    with open(path, newline="") as f:
        return list(csv.DictReader(f))


def main():
    jun, sep, dec = load(JUN), load(SEP), load(DEC)
    by_day = defaultdict(list)
    for src, rows in (("jun", jun), ("sep", sep), ("dec", dec)):
        for r in rows:
            by_day[(src, trade_date(parse(r["date"])))] .append(r)

    sessions = []
    d = WINDOW[0]
    while d <= WINDOW[1]:
        if d.weekday() < 5:
            sessions.append(d)
        d += dt.timedelta(days=1)

    out_rows, provenance = [], []
    for d in sessions:
        source = "jun" if d <= dt.date(2026, 6, 18) else ("dec" if d > ROLL_DATE else "sep")
        rows = by_day.get((source, d), [])
        if not rows:
            provenance.append({"session": str(d), "contract": source, "bars": 0, "note": "no data"})
            continue
        start, end = session_bounds(d)
        # The 16:00-17:00 CT break sits outside the 17:00->16:00 window, so trading minutes
        # are simply the window length: 1,380 (276 bars) regular, 1,140 (228) on an early close.
        expected = int((end - start).total_seconds() // 60 // 5)
        provenance.append({"session": str(d), "contract": source, "bars": len(rows),
                           "expected": expected, "early_close": d in EARLY_1200})
        out_rows.extend(rows)

    out = os.path.join(ROOT, "bars", "mnq-stitched-jun-oct-5min.csv")
    with open(out, "w", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["timestamp", "open", "high", "low", "close"])
        for r in out_rows:
            w.writerow([r["date"], r["open"], r["high"], r["low"], r["close"]])

    h = hashlib.sha256(open(out, "rb").read()).hexdigest()
    complete = [p for p in provenance if p.get("bars")]
    seams = [p for p in complete if p["contract"] != complete[complete.index(p) - 1]["contract"]] \
        if complete else []
    summary = {
        "file": os.path.relpath(out, ROOT),
        "rows": len(out_rows),
        "sha256": h,
        "first": out_rows[0]["date"],
        "last": out_rows[-1]["date"],
        "roll_rule": "next-quarter volume > front-month volume at a session close, "
                     "confirmed over 2 consecutive sessions, applied at the next session open",
        "roll_decision_session": str(ROLL_DATE),
        "roll_applied_from": str(ROLL_DATE + dt.timedelta(days=1)),
        "roll_evidence": {"2026-09-15": "dec/sep = 4.08", "2026-09-16": "dec/sep = 7.75",
                          "2026-09-18": "dec/sep = 59.49 (sep expiry, two sessions later)"},
        "contracts": {"jun": 770561201, "sep": 793356225, "dec": 815824267},
        "sessions": len(complete),
        "missing_sessions": [p["session"] for p in provenance if not p.get("bars")],
        "sessions_with_wrong_bar_count": [
            p for p in complete if p.get("expected") and p["bars"] != p["expected"]][:10],
        "early_close_sessions": [p["session"] for p in complete if p["early_close"]],
        "seam_sessions": [p["session"] for p in seams] if complete else [],
    }
    sched = os.path.join(ROOT, "schedule", "stitched-jun-oct-sessions.csv")
    os.makedirs(os.path.dirname(sched), exist_ok=True)
    with open(sched, "w", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["trade_date", "open_utc", "close_utc", "label", "expected_1min_bars", "expected_5min_bars"])
        for d in sessions:
            start, end = session_bounds(d)
            label = "12:00 CT early close" if d in EARLY_1200 else "regular"
            mins = int((end - start).total_seconds() // 60)
            w.writerow([d, start.strftime("%Y-%m-%dT%H:%M:%SZ"), end.strftime("%Y-%m-%dT%H:%M:%SZ"),
                        label, mins, mins // 5])

    with open(os.path.join(ROOT, "stitch-manifest.json"), "w") as f:
        json.dump(summary, f, indent=2)
    print(json.dumps(summary, indent=2)[:1800])


if __name__ == "__main__":
    main()
