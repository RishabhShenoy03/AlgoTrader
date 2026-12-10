#!/usr/bin/env python3
"""Prepare the prop-firm simulator input from the raw IBKR bars.

The rules file (configs/prop-topstep-50k.conf) encodes Topstep's session in Central
Time with a single UTC offset, so a series that spans a DST change needs either two
runs or a corrected offset. This script therefore writes two inputs:

  bars/mnq-front-1min-cst.csv   Nov 2 - Dec 8 2026, all CST (offset -360), the
                                default input for prop_sim
  bars/mnq-front-1min-cdt.csv   Oct 26 - Nov 1 2026, all CDT (offset -300)

Usage: python3 prepare_prop_input.py
"""
import csv
import datetime as dt
import os
from zoneinfo import ZoneInfo

CT = ZoneInfo("America/Chicago")
UTC = dt.timezone.utc
ROOT = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(ROOT, "bars", "mnq-2026-12-1min-raw.csv")
OUT = os.path.join(ROOT, "bars")


def main():
    os.makedirs(OUT, exist_ok=True)
    rows = list(csv.DictReader(open(SRC)))
    cst, cdt = [], []
    for r in rows:
        t = dt.datetime.strptime(r["date"], "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)
        line = [r["date"], r["open"], r["high"], r["low"], r["close"]]
        if t >= dt.datetime(2026, 11, 2, tzinfo=UTC):
            cst.append(line)
        else:
            cdt.append(line)
    for name, data in (("mnq-front-1min-cst.csv", cst), ("mnq-front-1min-cdt.csv", cdt)):
        path = os.path.join(OUT, name)
        with open(path, "w", newline="") as f:
            w = csv.writer(f)
            w.writerow(["timestamp", "open", "high", "low", "close"])
            w.writerows(data)
        print(f"{name}: {len(data)} bars {data[0][0]} .. {data[-1][0]}")

    sessions = sorted({r[0][:10] for r in cst})
    mondays = [d for d in sessions if dt.date.fromisoformat(d).weekday() == 0]
    print(f"CST slice: {len(cst)} bars, {len(sessions)} calendar days touched, "
          f"{len(mondays)} Mondays: {mondays}")


if __name__ == "__main__":
    main()
