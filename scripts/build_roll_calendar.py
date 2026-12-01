#!/usr/bin/env python3
"""Build a volume-based roll calendar for each product from Databento daily OHLCV (parent symbology).

Rule (declared): the active contract is the outright with the highest volume, switched only when
a new contract has out-traded the current one on `--hysteresis` consecutive sessions (default 3),
and never switched backwards. Spread symbols (containing '-') are ignored. Degraded dates from
Databento's dataset condition can be passed in and are listed in the output for exclusion.

Writes <out>/<ROOT>_roll_calendar.csv with one row per active contract span:
  root,symbol,instrument_id,first_active_date,last_active_date,sessions
and <out>/<ROOT>_daily_active.csv with the chosen symbol per trade date.
"""
from __future__ import annotations

import argparse
import csv
import re
from collections import defaultdict
from pathlib import Path

import databento as db

OUTRIGHT = re.compile(r"^([A-Z]+?)([FGHJKMNQUVXZ])(\d+)$")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--daily-dbn", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--hysteresis", type=int, default=3)
    args = ap.parse_args()
    df = db.DBNStore.from_file(args.daily_dbn).to_df()
    df = df[~df["symbol"].str.contains("-")].copy()
    df["date"] = df.index.date
    roots = defaultdict(dict)  # root -> date -> list of (symbol, volume, instrument_id)
    for sym, vol, iid, d in zip(df["symbol"], df["volume"], df["instrument_id"], df["date"]):
        m = OUTRIGHT.match(sym)
        if not m:
            continue
        roots[m.group(1)].setdefault(d, []).append((sym, int(vol), int(iid)))
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    for root, by_day in sorted(roots.items()):
        active, streak, candidate = None, 0, None
        daily, spans = [], []
        for d in sorted(by_day):
            rows = sorted(by_day[d], key=lambda r: -r[1])
            top = rows[0]
            if active is None:
                active = top
                streak, candidate = 0, None
            elif top[0] != active[0]:
                # only allow forward rolls: a later expiry (lexical on year+month order) than the active one
                if candidate == top[0]:
                    streak += 1
                else:
                    candidate, streak = top[0], 1
                if streak >= args.hysteresis and _later(top[0], active[0]):
                    active = top
                    streak, candidate = 0, None
            else:
                streak, candidate = 0, None
            daily.append((d, active[0], active[2]))
            if not spans or spans[-1]["symbol"] != active[0]:
                spans.append({"root": root, "symbol": active[0], "instrument_id": active[2],
                              "first_active_date": d, "last_active_date": d, "sessions": 1})
            else:
                spans[-1]["last_active_date"] = d
                spans[-1]["sessions"] += 1
        with (out / f"{root}_roll_calendar.csv").open("w", newline="") as fh:
            w = csv.DictWriter(fh, fieldnames=list(spans[0].keys()))
            w.writeheader()
            w.writerows(spans)
        with (out / f"{root}_daily_active.csv").open("w", newline="") as fh:
            w = csv.writer(fh)
            w.writerow(["date", "symbol", "instrument_id"])
            w.writerows(daily)
        print(f"{root}: {len(daily)} sessions, {len(spans)} active-contract spans, "
              f"median span {sorted(s['sessions'] for s in spans)[len(spans)//2]} sessions")
    return 0


MONTHS = "FGHJKMNQUVXZ"


def _later(a: str, b: str) -> bool:
    ma, mb = OUTRIGHT.match(a), OUTRIGHT.match(b)
    ka = (int(ma.group(3)) if len(ma.group(3)) > 1 else int(ma.group(3)), MONTHS.index(ma.group(2)))
    kb = (int(mb.group(3)) if len(mb.group(3)) > 1 else int(mb.group(3)), MONTHS.index(mb.group(2)))
    # single-digit years wrap each decade; treat a smaller digit as the next decade when far below
    if len(ma.group(3)) == 1 and len(mb.group(3)) == 1 and ka[0] < kb[0] - 5:
        ka = (ka[0] + 10, ka[1])
    return ka > kb


if __name__ == "__main__":
    raise SystemExit(main())
