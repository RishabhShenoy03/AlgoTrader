#!/usr/bin/env python3
"""Turn Databento 1-minute OHLCV (parent symbology, all expiries) into the project's bar CSVs.

For each product root: pick the active contract per trade date from a roll calendar
(<ROOT>_daily_active.csv), keep only bars inside the declared UTC session schedule, drop whole
sessions listed in --exclude-dates, aggregate to --minutes bars by bar-start slot (a slot with no
1-minute bar stays missing, by design), and write

  <out>/<ROOT>_<minutes>m_bars.csv        date,ticker,open,high,low,close,volume (UTC bar start)
  <out>/<ROOT>_<minutes>m_sessions.csv    per-session completeness: bars_expected, bars_seen, contract
  <out>/<ROOT>_<minutes>m_manifest.json   inputs, hashes, counts

Databento OHLCV ts_event is the bar OPEN, so no shifting is needed.
"""
from __future__ import annotations

import argparse
import csv
import datetime as dt
import hashlib
import json
import re
from collections import defaultdict
from pathlib import Path

import databento as db
import pandas as pd

OUTRIGHT = re.compile(r"^([A-Z]+?)([FGHJKMNQUVXZ])(\d+)$")


def sha256(p: Path) -> str:
    h = hashlib.sha256()
    with p.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def read_schedule(path: Path):
    rows = []
    with path.open() as fh:
        for r in csv.DictReader(fh):
            rows.append((r["session_id"], pd.Timestamp(r["start_utc"]), pd.Timestamp(r["end_utc"])))
    return rows


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dbn", required=True, nargs="+", help="ohlcv-1m DBN file(s)")
    ap.add_argument("--roots", default="GC,MGC,MCL")
    ap.add_argument("--calendars", required=True, help="dir with <ROOT>_daily_active.csv")
    ap.add_argument("--schedule", required=True)
    ap.add_argument("--exclude-dates", default="", help="comma list or @file of YYYY-MM-DD trade dates to drop")
    ap.add_argument("--minutes", type=int, default=15)
    ap.add_argument("--ticker", type=int, default=1)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    excl = set()
    if args.exclude_dates.startswith("@"):
        excl = {l.strip() for l in Path(args.exclude_dates[1:]).read_text().splitlines() if l.strip()}
    elif args.exclude_dates:
        excl = {s.strip() for s in args.exclude_dates.split(",")}
    schedule = read_schedule(Path(args.schedule))
    starts = pd.DatetimeIndex([s for _, s, _ in schedule])
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)

    frames = []
    for f in args.dbn:
        frames.append(db.DBNStore.from_file(f).to_df()[["symbol", "open", "high", "low", "close", "volume"]])
    df = pd.concat(frames).sort_index()
    df = df[~df["symbol"].str.contains("-")]
    df["root"] = df["symbol"].str.extract(OUTRIGHT.pattern)[0]
    df.index.name = "ts"

    for root in args.roots.split(","):
        active = pd.read_csv(Path(args.calendars) / f"{root}_daily_active.csv", parse_dates=["date"])
        active_by_date = dict(zip(active["date"].dt.date, active["symbol"]))
        d = df[df["root"] == root].copy()
        # session assignment by searchsorted on declared starts
        idx = starts.searchsorted(d.index, side="right") - 1
        d["sidx"] = idx
        ok = idx >= 0
        ends = pd.DatetimeIndex([e for _, _, e in schedule])
        inside = ok & (d.index.values < ends[idx.clip(min=0)].values)
        dropped_outside = int((~inside).sum())
        d = d[inside]
        d["session_id"] = [schedule[i][0] for i in d["sidx"]]
        d["td"] = pd.to_datetime(d["session_id"]).dt.date
        d = d[~d["session_id"].isin(excl)]
        d["want"] = [active_by_date.get(t) for t in d["td"]]
        no_active = int(d["want"].isna().sum())
        d = d[d["symbol"] == d["want"]]
        # aggregate to N-minute slots by bar start
        slot = d.index.floor(f"{args.minutes}min")
        g = d.groupby([slot, "session_id", "symbol"])
        bars = g.agg(open=("open", "first"), high=("high", "max"), low=("low", "min"), close=("close", "last"),
                     volume=("volume", "sum")).reset_index().rename(columns={"level_0": "date", "ts": "date"})
        bars = bars.sort_values("date")
        path = out / f"{root}_{args.minutes}m_bars.csv"
        with path.open("w", newline="") as fh:
            w = csv.writer(fh, lineterminator="\n")
            w.writerow(["date", "ticker", "open", "high", "low", "close", "volume"])
            for r in bars.itertuples(index=False):
                w.writerow([r.date.strftime("%Y-%m-%dT%H:%M:%SZ"), args.ticker, f"{r.open:.2f}", f"{r.high:.2f}",
                            f"{r.low:.2f}", f"{r.close:.2f}", int(r.volume)])
        # completeness per session
        sess = []
        per = bars.groupby("session_id").agg(bars_seen=("date", "size"), contract=("symbol", "first"))
        for sid, s, e in schedule:
            if sid in per.index:
                expected = int((e - s).total_seconds() // (60 * args.minutes))
                sess.append({"session_id": sid, "bars_expected": expected, "bars_seen": int(per.loc[sid, "bars_seen"]),
                             "contract": per.loc[sid, "contract"]})
        spath = out / f"{root}_{args.minutes}m_sessions.csv"
        with spath.open("w", newline="") as fh:
            w = csv.DictWriter(fh, fieldnames=["session_id", "bars_expected", "bars_seen", "contract"], lineterminator="\n")
            w.writeheader()
            w.writerows(sess)
        complete = sum(1 for r in sess if r["bars_seen"] == r["bars_expected"])
        man = {"root": root, "minutes": args.minutes, "inputs": [{"file": f, "sha256": sha256(Path(f))} for f in args.dbn],
               "schedule": str(args.schedule), "schedule_sha256": sha256(Path(args.schedule)),
               "calendar": f"{root}_daily_active.csv", "excluded_sessions": sorted(excl),
               "one_minute_rows_outside_sessions": dropped_outside, "one_minute_rows_without_active_contract": no_active,
               "bars": int(len(bars)), "sessions": len(sess), "sessions_complete": complete,
               "bars_sha256": sha256(path), "generated_utc": dt.datetime.now(dt.timezone.utc).isoformat()}
        (out / f"{root}_{args.minutes}m_manifest.json").write_text(json.dumps(man, indent=2))
        print(f"{root}: {len(bars)} {args.minutes}m bars, {len(sess)} sessions ({complete} complete), "
              f"dropped outside-session 1m rows {dropped_outside}, no-active {no_active}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
