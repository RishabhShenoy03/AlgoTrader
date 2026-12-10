#!/usr/bin/env python3
"""Apply the predeclared roll rule to the collected volumes.

Rule (fixed before the first session, see contract.json):
  * roll when the next contract's session volume exceeds the active contract's on TWO
    consecutive sessions, effective at the following session's 17:00 CT open;
  * fallback: trade date 2026-12-15, three trading days before the 2026-12-18 expiry.

Only COMPLETE sessions that were actually observed count. The decision, with both volumes and a
UTC timestamp, is appended to roll.csv and the active contract is switched in contract.json.
Switching leaves `next` unresolved on purpose: the following contract must be resolved through
IBKR before it can be collected, and guessing an identifier is exactly what the rule forbids.
"""
import argparse
import csv
import datetime as dt
import json
import os
import sys
from collections import defaultdict

UTC = dt.timezone.utc


def session_volumes(path: str) -> dict[tuple[str, str], float]:
    """{(session_date, contract): volume} using the CME trade date (17:00 CT rolls the day)."""
    out: dict[tuple[str, str], float] = defaultdict(float)
    if not os.path.exists(path):
        return out
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            t = dt.datetime.strptime(r["market_ts"], "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)
            ct = t.astimezone(dt.timezone(dt.timedelta(hours=-6)))
            day = ct.date() + dt.timedelta(days=1) if ct.hour >= 17 else ct.date()
            out[(str(day), r["contract"])] += float(r["volume"] or 0)
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", required=True, help="shadow directory holding contract.json and live/")
    ap.add_argument("--fallback-date", default="2026-12-15")
    ap.add_argument("--apply", action="store_true", help="switch the contract if the rule fires")
    a = ap.parse_args()

    cfg_path = os.path.join(a.dir, "contract.json")
    cfg = json.load(open(cfg_path))
    active, nxt = cfg["active"], cfg.get("next")
    if not nxt:
        print("no next contract configured; nothing to decide")
        return 0

    vol = session_volumes(os.path.join(a.dir, "live", "observed.csv"))
    vol.update(session_volumes(os.path.join(a.dir, "live", "next", "observed.csv")))
    sessions = sorted({d for (d, _) in vol})
    rows = []
    for d in sessions:
        av = vol.get((d, active["label"]), 0.0)
        nv = vol.get((d, nxt["label"]), 0.0)
        if av or nv:
            rows.append((d, av, nv))

    streak = 0
    decision = None
    for d, av, nv in rows[-4:]:
        if nv > av > 0:
            streak += 1
        else:
            streak = 0
        if streak >= 2:
            decision = ("volume", d, av, nv)
            break
    if decision is None:
        for d, av, nv in rows:
            if d >= a.fallback_date:
                decision = ("fallback", d, av, nv)
                break

    for d, av, nv in rows:
        print(f"  {d}  {active['label']} {av:,.0f}  {nxt['label']} {nv:,.0f}  "
              f"ratio {nv / av if av else 0:.3f}")

    if decision is None:
        print("no roll yet: neither the two-session volume rule nor the fallback date has arrived")
        return 0

    kind, d, av, nv = decision
    stamp = dt.datetime.now(UTC).strftime("%Y-%m-%dT%H:%M:%SZ")
    print(f"ROLL DUE ({kind}) at session {d}: {active['label']} {av:,.0f} vs {nxt['label']} {nv:,.0f}")
    if not a.apply:
        print("(dry run; pass --apply to switch)")
        return 0

    with open(os.path.join(a.dir, "roll.csv"), "a", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        if f.tell() == 0:
            w.writerow(["decided_utc", "trigger", "session", "from_label", "from_con_id",
                        "from_volume", "to_label", "to_con_id", "to_volume"])
        w.writerow([stamp, kind, d, active["label"], active["con_id"], int(av),
                    nxt["label"], nxt["con_id"], int(nv)])

    cfg["active"] = nxt
    cfg["next"] = None
    cfg["decided_utc"] = stamp
    cfg["roll_history"] = cfg.get("roll_history", [])
    cfg["roll_history"].append({"decided_utc": stamp, "trigger": kind, "session": d,
                                "from": active["label"], "to": nxt["label"]})
    json.dump(cfg, open(cfg_path, "w"), indent=2)
    print(f"active is now {nxt['label']}; resolve the following contract before the next roll")
    return 0


if __name__ == "__main__":
    sys.exit(main())
