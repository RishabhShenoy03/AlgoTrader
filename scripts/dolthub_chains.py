#!/usr/bin/env python3
"""Fetch monthly SPY put chains from the free DoltHub `post-no-preference/options` database.

The public SQL API times out on wide scans but answers point lookups on the (date, symbol, ...)
key in a second or two, so this loader works expiry by expiry: for each third-Friday expiration E
it probes the first snapshot date on or after E (up to --max-probe days), then pulls the put chain
for the next monthly expiration on that snapshot. Everything is cached to a JSON file so re-runs
cost nothing and the dataset used by the experiment is a committed artefact with a hash.
"""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import time
import urllib.parse
import urllib.request
from pathlib import Path

API = "https://www.dolthub.com/api/v1alpha1/post-no-preference/options/master?q="


def query(sql: str, timeout: int = 90, retries: int = 3):
    for attempt in range(retries):
        try:
            req = urllib.request.Request(API + urllib.parse.quote(sql), headers={"User-Agent": "Mozilla/5.0 (research)"})
            with urllib.request.urlopen(req, timeout=timeout) as r:
                out = json.load(r)
            if out.get("query_execution_status") in ("Success", "RowLimit"):
                return out.get("rows", [])
            if "deadline" in out.get("query_execution_message", ""):
                time.sleep(2)
                continue
            return out.get("rows", [])
        except Exception:
            time.sleep(3)
    return None


def third_friday(year: int, month: int) -> dt.date:
    d = dt.date(year, month, 15)
    while d.weekday() != 4:
        d += dt.timedelta(days=1)
    return d


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--symbol", default="SPY")
    ap.add_argument("--start", default="2019-03")
    ap.add_argument("--end", default="2026-06")
    ap.add_argument("--max-probe", type=int, default=6)
    ap.add_argument("--strike-band", type=float, default=0.12, help="fraction of spot around which strikes are pulled")
    ap.add_argument("--spot-csv", required=True, help="daily SPY bars (date,...,close) for the strike band")
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    spot = {}
    import csv
    with open(args.spot_csv) as fh:
        for r in csv.DictReader(fh):
            spot[dt.date.fromisoformat(r["date"][:10])] = float(r["close"])
    out = Path(args.out)
    cache = json.loads(out.read_text()) if out.exists() else {"symbol": args.symbol, "expiries": {}}
    y0, m0 = map(int, args.start.split("-"))
    y1, m1 = map(int, args.end.split("-"))
    months = []
    y, m = y0, m0
    while (y, m) <= (y1, m1):
        months.append((y, m))
        y, m = (y + 1, 1) if m == 12 else (y, m + 1)
    for i, (y, m) in enumerate(months):
        E = third_friday(y, m)
        ny, nm = (y + 1, 1) if m == 12 else (y, m + 1)
        E_next = third_friday(ny, nm)
        key = E.isoformat()
        if key in cache["expiries"] and cache["expiries"][key].get("puts"):
            continue
        rec = {"expiry": key, "next_expiry": E_next.isoformat(), "snapshot": None, "puts": [], "note": ""}
        # probe first snapshot on/after E
        for k in range(args.max_probe + 1):
            d = E + dt.timedelta(days=k)
            rows = query(f"SELECT date FROM option_chain WHERE date='{d.isoformat()}' AND act_symbol='{args.symbol}' LIMIT 1")
            if rows:
                rec["snapshot"] = d.isoformat()
                break
        if rec["snapshot"] is None:
            rec["note"] = "no snapshot within probe window"
            cache["expiries"][key] = rec
            print(key, rec["note"])
            continue
        s_date = dt.date.fromisoformat(rec["snapshot"])
        # spot: last available close on/before snapshot
        sp = None
        for k in range(0, 5):
            sp = spot.get(s_date - dt.timedelta(days=k))
            if sp:
                break
        rec["spot_close"] = sp
        # candidate expirations near E_next (the listed monthly may be Thursday if Friday is a holiday)
        # DoltHub labels some monthly expirations by the Monday after the third Friday (+3) or by
        # the Thursday before a holiday (-1); probe those offsets and take the first with rows.
        exp_rows = None
        for k in (0, 3, -1, 1, 2, -2):
            ex = (E_next + dt.timedelta(days=k)).isoformat()
            lo_k, hi_k = (sp * (1 - args.strike_band), sp * (1 + args.strike_band)) if sp else (0, 1e9)
            rows = query(f"SELECT strike,bid,ask,vol,delta,expiration FROM option_chain WHERE date='{rec['snapshot']}' AND act_symbol='{args.symbol}' "
                         f"AND expiration='{ex}' AND call_put='Put' AND strike BETWEEN {lo_k:.2f} AND {hi_k:.2f} ORDER BY strike")
            if rows:
                exp_rows = rows
                rec["expiration_used"] = ex
                break
        if not exp_rows:
            rec["note"] = "no put rows for the next monthly expiration"
        else:
            rec["puts"] = [{k: (float(v) if k != "expiration" else v) for k, v in r.items()} for r in exp_rows]
        cache["expiries"][key] = rec
        out.write_text(json.dumps(cache, indent=1))
        print(key, "snapshot", rec["snapshot"], "spot", sp, "puts", len(rec["puts"]), rec["note"])
    cache["sha256_note"] = "hash of this file is recorded by the experiment manifest"
    out.write_text(json.dumps(cache, indent=1))
    print("written", out, "sha256", hashlib.sha256(out.read_bytes()).hexdigest())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
