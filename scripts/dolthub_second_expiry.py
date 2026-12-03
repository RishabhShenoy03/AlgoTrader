#!/usr/bin/env python3
"""For each snapshot in a rolling-chain JSON, also pull the puts of the stored expiration nearest to
--target-days (default 14) ahead. Used by experiment 14 (short-dated OTM put-writing)."""
from __future__ import annotations

import argparse
import datetime as dt
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from dolthub_roll_chain import query  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--chains", required=True)
    ap.add_argument("--symbol", default="SPY")
    ap.add_argument("--target-days", type=int, default=14)
    ap.add_argument("--min-days", type=int, default=9)
    ap.add_argument("--max-days", type=int, default=19)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    cycles = json.loads(Path(args.chains).read_text())["cycles"]
    out = Path(args.out)
    done = json.loads(out.read_text()) if out.exists() else {"symbol": args.symbol, "cycles": []}
    have = {c["snapshot"] for c in done["cycles"]}
    for c in cycles:
        snap = c.get("snapshot")
        if not snap or snap in have:
            continue
        sd = dt.date.fromisoformat(snap)
        cands = []
        for e in c.get("expirations_available", []):
            days = (dt.date.fromisoformat(e) - sd).days
            if args.min_days <= days <= args.max_days:
                cands.append((abs(days - args.target_days), e))
        rec = {"snapshot": snap, "spot_close": c.get("spot_close"), "puts": []}
        if cands:
            ex = min(cands)[1]
            rows = query(f"SELECT strike,bid,ask,vol,delta FROM option_chain WHERE date='{snap}' AND act_symbol='{args.symbol}' "
                         f"AND expiration='{ex}' AND call_put='Put' ORDER BY strike") or []
            rec["expiration"] = ex
            rec["puts"] = [{k: float(v) for k, v in r.items()} for r in rows]
        else:
            rec["note"] = "no expiration in the 9 to 19 day window"
        done["cycles"].append(rec)
        out.write_text(json.dumps(done, indent=1))
        print(snap, rec.get("expiration"), len(rec["puts"]), rec.get("note", ""))
    print("done:", len(done["cycles"]), "with puts:", sum(1 for c in done["cycles"] if c["puts"]))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
