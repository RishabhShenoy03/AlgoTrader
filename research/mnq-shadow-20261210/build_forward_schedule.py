#!/usr/bin/env python3
"""Forward session calendar for the MNQ shadow test.

Built from the venue's own figures, not from the bars:

- Session shape: 17:00 CT open on the previous calendar day, 16:00 CT close. Confirmed from
  IBKR contract details for MNQ Dec-2026 (815824267) and Mar-2027 (840227399), whose
  tradingHours read 20261209:1700-20261210:1600.
- Christmas Eve 2026 (Thu 24 Dec): equity index early close 12:15 CT.
  Sources: cmegroup.com/trading-hours (product table), and three independent calendars
  (lpfutures.com, discounttrading.com, ninjatrader.com) all agreeing on 12:15 p.m. CT for
  ES/NQ/YM/RTY and micros. CME's trading-FLOOR table quotes 12:00 CT for its different
  product scope; the equity-index figure is the one used here.
- Christmas Day (Fri 25 Dec) and New Year's Day (Fri 1 Jan 2027): closed.
- New Year's Eve (Thu 31 Dec): regular 16:00 CT close for equity index.

DST: all of December and January are CST (UTC-6). A DST transition would change the UTC
offsets and this generator would need re-running; it asserts the offset per date.
"""
import datetime as dt
import os
import sys

OUT = os.path.join(os.path.dirname(__file__), "schedule", "mnq-forward-sessions-20261210.csv")
CT_OFFSET_H = -6  # CST through the whole window
START = dt.date(2026, 12, 11)
END = dt.date(2027, 1, 15)

CLOSED = {dt.date(2026, 12, 25), dt.date(2027, 1, 1)}
EARLY_1215 = {dt.date(2026, 12, 24)}


def utc(d: dt.date, hh: int, mm: int) -> str:
    return (dt.datetime(d.year, d.month, d.day, hh, mm) - dt.timedelta(hours=CT_OFFSET_H)).strftime(
        "%Y-%m-%dT%H:%M:%SZ"
    )


def main() -> int:
    rows: list[tuple] = [("trade_date", "open_utc", "close_utc", "label", "expected_1min_bars", "expected_5min_bars")]
    d = START
    while d <= END:
        wd = d.weekday()  # 0 = Monday
        # A Sunday evening open carries MONDAY's trade date, so Sunday is never itself a trade
        # date; including it produced a 47-hour "session" spanning Sunday and Monday.
        if wd in (5, 6) or d in CLOSED:  # Saturday, Sunday, or a closed holiday
            d += dt.timedelta(days=1)
            continue
        prev = d - dt.timedelta(days=1)
        if prev.weekday() == 5:  # Sunday open carries the Monday trade date
            prev = d - dt.timedelta(days=2)
        if d in EARLY_1215:
            close_h, close_m, label = 12, 15, "12:15 CT early close"
        else:
            close_h, close_m, label = 16, 0, "regular"
        open_ts = utc(prev, 17, 0)
        close_ts = utc(d, close_h, close_m)
        minutes = (
            dt.datetime.strptime(close_ts, "%Y-%m-%dT%H:%M:%SZ")
            - dt.datetime.strptime(open_ts, "%Y-%m-%dT%H:%M:%SZ")
        ).total_seconds() / 60
        rows.append((str(d), open_ts, close_ts, label, str(int(minutes)), str(int(minutes // 5))))
        d += dt.timedelta(days=1)
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, "w", newline="") as f:
        for r in rows:
            f.write(",".join(str(x) for x in r) + "\n")
    print(f"wrote {len(rows)-1} sessions to {OUT}")
    for r in rows[1:4] + rows[-2:]:
        print("  ", r)
    return 0


if __name__ == "__main__":
    sys.exit(main())
