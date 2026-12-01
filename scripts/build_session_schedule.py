#!/usr/bin/env python3
"""Generate the UTC session schedule used by `crt-clock --utc-session-schedule` and the research
scripts from pandas_market_calendars, instead of a hand-prepared file.

Output format (project convention): session_id,start_utc,end_utc with [start, end) in canonical
UTC on the 15-minute grid. session_id is the CME trade date (the ET calendar date the session
closes on). A sidecar JSON records the calendar name, library version, date span and SHA-256.

The library encodes CME's published product hours and holiday/early-close rules; it is still a
third-party reconstruction, so the sidecar is the provenance and the --check option diffs the
schedule against an observed bar file (sessions with bars but no schedule row, and the reverse).
"""
from __future__ import annotations

import argparse
import csv
import datetime as dt
import hashlib
import json
from pathlib import Path

import pandas as pd
import pandas_market_calendars as pmc


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--calendar", default="CMEGlobex_GC")
    ap.add_argument("--start", default="2010-06-01")
    ap.add_argument("--end", default="2027-12-31")
    ap.add_argument("--out", required=True)
    ap.add_argument("--check", help="bar CSV (date,ticker,open,...) with UTC timestamps to diff against")
    args = ap.parse_args()

    cal = pmc.get_calendar(args.calendar)
    sched = cal.schedule(start_date=args.start, end_date=args.end)
    rows = []
    for trade_date, r in sched.iterrows():
        start, end = r["market_open"].tz_convert("UTC"), r["market_close"].tz_convert("UTC")
        if start.minute % 15 or end.minute % 15:
            raise SystemExit(f"session {trade_date.date()} not on the 15-minute grid: {start} {end}")
        rows.append({"session_id": trade_date.date().isoformat(),
                     "start_utc": start.strftime("%Y-%m-%dT%H:%M:%SZ"),
                     "end_utc": end.strftime("%Y-%m-%dT%H:%M:%SZ")})
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    with out.open("w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=["session_id", "start_utc", "end_utc"], lineterminator="\n")
        w.writeheader()
        w.writerows(rows)
    side = {"calendar": args.calendar, "pandas_market_calendars": pmc.__version__, "start": args.start,
            "end": args.end, "sessions": len(rows), "generated_utc": dt.datetime.now(dt.timezone.utc).isoformat(),
            "sha256": hashlib.sha256(out.read_bytes()).hexdigest(),
            "note": "third-party reconstruction of CME product hours and holidays; verify disputed dates against CME notices"}
    out.with_suffix(".sidecar.json").write_text(json.dumps(side, indent=2))
    print(json.dumps(side, indent=2))

    if args.check:
        bars = pd.read_csv(args.check, usecols=["date"])
        ts = pd.to_datetime(bars["date"], utc=True)
        starts = pd.to_datetime([r["start_utc"] for r in rows], utc=True)
        ends = pd.to_datetime([r["end_utc"] for r in rows], utc=True)
        inside = pd.Series(False, index=range(len(ts)))
        idx = starts.searchsorted(ts, side="right") - 1
        ok = idx >= 0
        inside[ok] = (ts[ok].values < ends[idx[ok]].values)
        outside = ts[~inside]
        sessions_with_bars = set()
        for t, i, ins in zip(ts, idx, inside):
            if ins:
                sessions_with_bars.add(rows[i]["session_id"])
        span = [r for r in rows if ts.min() <= pd.Timestamp(r["start_utc"]) <= ts.max()]
        empty = [r["session_id"] for r in span if r["session_id"] not in sessions_with_bars]
        print(f"check: {len(ts)} bars, {len(outside)} outside any declared session, "
              f"{len(empty)} declared sessions in the bar span with no bars")
        if len(outside):
            print(" first bars outside sessions:", [str(x) for x in outside[:10]])
        if empty:
            print(" declared-but-empty sessions:", empty[:20])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
