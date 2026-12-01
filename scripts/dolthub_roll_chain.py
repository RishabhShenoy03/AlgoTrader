#!/usr/bin/env python3
"""Build a rolling chain of ~4-week SPY puts from the free DoltHub options archive.

The archive stores only three expirations per snapshot (about 2 weeks, about 4 weeks and about
2 months out) and 10 to 27 strikes around the money, so the exact Cboe PUT roll (one-month option
sold at each monthly expiration) is not reconstructible. The closest faithful construction is a
rolling 4-week cycle: on roll date R (first snapshot on/after the previous expiration) choose the
stored expiration nearest to R + 28 days (21 to 35 days), pull its puts, and set the next roll
date to that expiration. Everything is cached to JSON; the experiment manifest hashes it.
"""
from __future__ import annotations

import argparse
import csv
import datetime as dt
import hashlib
import json
import time
import urllib.parse
import urllib.request
from pathlib import Path

API = "https://www.dolthub.com/api/v1alpha1/post-no-preference/options/master?q="


def query(sql, timeout=90, retries=3):
    for _ in range(retries):
        try:
            req = urllib.request.Request(API + urllib.parse.quote(sql), headers={"User-Agent": "Mozilla/5.0 (research)"})
            with urllib.request.urlopen(req, timeout=timeout) as r:
                out = json.load(r)
            if out.get("query_execution_status") in ("Success", "RowLimit"):
                return out.get("rows", [])
            time.sleep(2)
        except Exception:
            time.sleep(3)
    return None


def first_snapshot(symbol, d, max_probe):
    for k in range(max_probe + 1):
        dd = d + dt.timedelta(days=k)
        rows = query(f"SELECT date FROM option_chain WHERE date='{dd.isoformat()}' AND act_symbol='{symbol}' LIMIT 1")
        if rows:
            return dd
    return None


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--symbol", default="SPY")
    ap.add_argument("--start", default="2019-03-15")
    ap.add_argument("--end", default="2026-06-30")
    ap.add_argument("--target-days", type=int, default=28)
    ap.add_argument("--min-days", type=int, default=21)
    ap.add_argument("--max-days", type=int, default=35)
    ap.add_argument("--max-probe", type=int, default=6)
    ap.add_argument("--spot-csv", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    spot = {}
    with open(args.spot_csv) as fh:
        for r in csv.DictReader(fh):
            spot[dt.date.fromisoformat(r["date"][:10])] = float(r["close"])
    out = Path(args.out)
    cache = json.loads(out.read_text()) if out.exists() else {"symbol": args.symbol, "cycles": []}
    cycles = cache["cycles"]
    end = dt.date.fromisoformat(args.end)
    roll = dt.date.fromisoformat(cycles[-1]["expiration"]) if cycles else dt.date.fromisoformat(args.start)
    while roll <= end:
        snap = first_snapshot(args.symbol, roll, args.max_probe)
        if snap is None:
            cycles.append({"roll_date": roll.isoformat(), "snapshot": None, "note": "no snapshot", "puts": []})
            roll = roll + dt.timedelta(days=7)
            out.write_text(json.dumps(cache, indent=1))
            continue
        exps = query(f"SELECT expiration, COUNT(*) n FROM option_chain WHERE date='{snap.isoformat()}' AND act_symbol='{args.symbol}' "
                     f"AND call_put='Put' GROUP BY expiration ORDER BY expiration LIMIT 20") or []
        cands = []
        for e in exps:
            ed = dt.date.fromisoformat(e["expiration"])
            days = (ed - snap).days
            if args.min_days <= days <= args.max_days:
                cands.append((abs(days - args.target_days), ed))
        rec = {"roll_date": roll.isoformat(), "snapshot": snap.isoformat(), "expirations_available": [e["expiration"] for e in exps], "puts": []}
        sp = None
        for k in range(0, 5):
            sp = spot.get(snap - dt.timedelta(days=k))
            if sp:
                break
        rec["spot_close"] = sp
        if not cands:
            rec["note"] = "no expiration in the 21 to 35 day window"
            cycles.append(rec)
            roll = snap + dt.timedelta(days=7)
            out.write_text(json.dumps(cache, indent=1))
            print(rec["roll_date"], rec["note"], rec["expirations_available"])
            continue
        ed = min(cands)[1]
        rec["expiration"] = ed.isoformat()
        rows = query(f"SELECT strike,bid,ask,vol,delta FROM option_chain WHERE date='{snap.isoformat()}' AND act_symbol='{args.symbol}' "
                     f"AND expiration='{ed.isoformat()}' AND call_put='Put' ORDER BY strike") or []
        rec["puts"] = [{k: float(v) for k, v in r.items()} for r in rows]
        cycles.append(rec)
        out.write_text(json.dumps(cache, indent=1))
        print(rec["roll_date"], "snap", rec["snapshot"], "exp", rec["expiration"], "spot", sp, "puts", len(rec["puts"]))
        roll = ed
    out.write_text(json.dumps(cache, indent=1))
    print("cycles:", len(cycles), "with puts:", sum(1 for c in cycles if c.get("puts")), "sha256", hashlib.sha256(out.read_bytes()).hexdigest())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
