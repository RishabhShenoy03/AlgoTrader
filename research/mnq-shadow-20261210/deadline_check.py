#!/usr/bin/env python3
"""Which bar price exists before the firm's 15:10 CT deadline?

Three different prices answer three different questions:

  modelled     the bar the offline runner flattens on: the last bar STARTING at or before the
               deadline. Its close is the last trade before 15:09:59.9 CT, but it only exists
               at 15:10:00 - the deadline itself.
  executable   the last bar whose close existed at or before the deadline (bar end <= deadline).
               This is the newest price an order could use and still be inside the rule.
  delayed      with a measured feed delay L, the newest price the process has actually seen at
               the deadline is the bar that closed at deadline - L.

The gap between the first and the others is not modelling noise: it is what a live run would
pay for exiting at the last possible moment on data it only receives ten minutes later.
"""
import csv
import datetime as dt
import os
import statistics
import sys
from zoneinfo import ZoneInfo

CT = ZoneInfo("America/Chicago")
UTC = dt.timezone.utc
ROOT = os.path.dirname(os.path.abspath(__file__))
RESEARCH = os.path.join(ROOT, "..", "mnq-prop-20261209")


def load_bars(path):
    out = []
    with open(path) as f:
        for r in csv.DictReader(f):
            ts = r["date"] if "date" in r else r["timestamp"]
            t = dt.datetime.strptime(ts, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)
            out.append((int(t.timestamp()), float(r["close"])))
    out.sort()
    return out


def median_interval(bars):
    diffs = [b[0] - a[0] for a, b in zip(bars, bars[1:]) if 0 < b[0] - a[0] <= 3600]
    return statistics.mode(diffs) if diffs else 60


def sessions(path):
    out = []
    with open(path) as f:
        for r in csv.DictReader(f):
            out.append(
                (
                    r["trade_date"],
                    int(dt.datetime.strptime(r["open_utc"], "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC).timestamp()),
                    int(dt.datetime.strptime(r["close_utc"], "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC).timestamp()),
                    r["label"],
                )
            )
    return out


def main() -> int:
    lag = int(sys.argv[1]) if len(sys.argv) > 1 else 600
    rows = []
    for res, barfile in (
        ("1min", "bars/mnq-2026-12-1min-raw.csv"),
        ("5min", "bars/mnq-2026-12-5min-raw.csv"),
    ):
        bars = load_bars(os.path.join(RESEARCH, barfile))
        interval = median_interval(bars)
        sch = sessions(os.path.join(RESEARCH, "schedule", "cme-equity-index-sessions.csv"))
        for date, open_ts, close_ts, label in sch:
            dl = min(open_ts + 1329 * 60, close_ts - 60)  # 15:09 CT, clipped by an early close
            own = [b for b in bars if open_ts <= b[0] <= close_ts]
            if not own:
                continue
            modelled = max((b for b in own if b[0] <= dl), key=lambda b: b[0], default=None)
            executable = max((b for b in own if b[0] + interval <= dl), key=lambda b: b[0], default=None)
            delayed = max((b for b in own if b[0] + interval <= dl - lag), key=lambda b: b[0], default=None)
            if not (modelled and executable and delayed):
                continue
            rows.append(
                {
                    "res": res,
                    "date": date,
                    "label": label,
                    "interval": interval,
                    "modelled": modelled,
                    "executable": executable,
                    "delayed": delayed,
                    "gap_exec": modelled[1] - executable[1],
                    "gap_delay": modelled[1] - delayed[1],
                    "modelled_lag_s": modelled[0] + interval - dl,
                }
            )

    print(f"feed delay assumed: {lag}s\n")
    for res in ("1min", "5min"):
        rs = [r for r in rows if r["res"] == res]
        if not rs:
            continue
        gaps = [abs(r["gap_exec"]) for r in rs]
        dgaps = [abs(r["gap_delay"]) for r in rs]
        lags = sorted({r["modelled_lag_s"] for r in rs})
        print(f"{res}: {len(rs)} sessions")
        print(f"  modelled flatten bar is knowable +{lags} s after the deadline")
        print(
            f"  |modelled - executable| median {statistics.median(gaps):.2f} pts, max {max(gaps):.2f} pts, "
            f"exact in {sum(1 for g in gaps if g == 0)}/{len(rs)}"
        )
        print(
            f"  |modelled - delayed({lag}s)| median {statistics.median(dgaps):.2f} pts, max {max(dgaps):.2f} pts, "
            f"exact in {sum(1 for g in dgaps if g == 0)}/{len(rs)}"
        )
        worst = max(rs, key=lambda r: abs(r["gap_delay"]))
        print(
            f"  worst delayed gap {worst['date']} ({worst['label']}): modelled "
            f"{worst['modelled'][1]:.2f} vs delayed {worst['delayed'][1]:.2f}"
        )
        early = [r for r in rs if r["label"] != "regular"]
        for r in early:
            print(
                f"  early close {r['date']} ({r['label']}): deadline bar "
                f"{dt.datetime.fromtimestamp(r['modelled'][0], UTC):%H:%M}Z modelled {r['modelled'][1]:.2f}, "
                f"executable {r['executable'][1]:.2f}, delayed {r['delayed'][1]:.2f}"
            )
    return 0


if __name__ == "__main__":
    sys.exit(main())
