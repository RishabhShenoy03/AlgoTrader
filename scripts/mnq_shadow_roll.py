#!/usr/bin/env python3
"""Apply the predeclared roll rule, from complete sessions only, at a session open.

Rule (fixed before the first session):
  * roll when the next contract's session volume exceeds the active contract's on TWO
    consecutive COMPLETE sessions;
  * fallback: trade date 2026-12-15, three trading days before the 2026-12-18 expiry.

Two things this version does differently from the one that ran in December:

  1. A session counts only when every bar the calendar expects has been collected for BOTH
     contracts. The earlier version counted a session that was fifteen minutes old, which is how
     the roll fired at 23:15Z on 2026-12-14 and left 2026-12-15 with five bars of one contract
     and 1,375 of another.
  2. A decision is recorded as PENDING and takes effect at the next session open. The contract
     is never switched inside a session.

roll.csv keeps one row per decision; the columns carry effective_open_utc and applied_utc.
"""
import argparse
import csv
import datetime as dt
import json
import os
import sys
from collections import defaultdict

UTC = dt.timezone.utc
FIELDS = ["decided_utc", "trigger", "session", "from_label", "from_con_id", "from_volume",
          "to_label", "to_con_id", "to_volume", "effective_open_utc", "applied_utc", "note"]


def parse(s: str) -> dt.datetime:
    return dt.datetime.strptime(s, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)


def iso(t: dt.datetime) -> str:
    return t.strftime("%Y-%m-%dT%H:%M:%SZ")


def load_schedule(path: str):
    out = []
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            out.append((r["trade_date"], parse(r["open_utc"]), parse(r["close_utc"]),
                        int(r["expected_1min_bars"])))
    return sorted(out, key=lambda x: x[1])


def volumes(paths):
    """{(session_date, contract): [volume, bar_count]} over complete local trade dates.

    Several files may hold the same bar (the next-contract feed is reused across rolls), so a
    bar is counted once per contract and minute, whichever file it came from.
    """
    vol: dict[tuple[str, str], list] = defaultdict(lambda: [0.0, 0])
    seen = set()
    for path in paths:
        if not os.path.exists(path):
            continue
        with open(path, newline="") as f:
            for r in csv.DictReader(f):
                t = parse(r["market_ts"])
                if (r["contract"], r["market_ts"]) in seen:
                    continue
                seen.add((r["contract"], r["market_ts"]))
                ct = t.astimezone(dt.timezone(dt.timedelta(hours=-6)))
                day = ct.date() + dt.timedelta(days=1) if ct.hour >= 17 else ct.date()
                v = vol[(str(day), r["contract"])]
                v[0] += float(r["volume"] or 0)
                v[1] += 1
    return vol


def read_roll(path: str):
    if not os.path.exists(path):
        return []
    with open(path, newline="") as f:
        return [{k: r.get(k, "") for k in FIELDS} for r in csv.DictReader(f)]


def write_roll(path: str, rows):
    with open(path, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=FIELDS, lineterminator="\n")
        w.writeheader()
        w.writerows(rows)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", required=True)
    ap.add_argument("--schedule", required=True)
    ap.add_argument("--fallback-date", default="")
    ap.add_argument("--apply", action="store_true")
    a = ap.parse_args()

    cfg_path = os.path.join(a.dir, "contract.json")
    roll_path = os.path.join(a.dir, "roll.csv")
    cfg = json.load(open(cfg_path))
    # The fallback is per roll, because it is tied to the ACTIVE contract's expiry. With the
    # old fixed 2026-12-15 sitting in the config, arming a next contract would have fired a
    # fallback roll at the next open on the first tick.
    fallback = a.fallback_date or cfg.get("fallback_trade_date", "")
    if not fallback:
        print("no fallback date configured; volume rule only")
    sched = load_schedule(a.schedule)
    now = dt.datetime.now(UTC)
    active, nxt, pending = cfg["active"], cfg.get("next"), cfg.get("pending_roll")

    # 1) A pending roll takes effect at, and only at, the scheduled open.
    if pending:
        eff = parse(pending["effective_open_utc"])
        if now >= eff:
            old = cfg["active"]
            cfg["active"] = pending["to"]
            cfg["next"] = None
            cfg["pending_roll"] = None
            cfg["decided_utc"] = pending["decided_utc"]
            cfg.setdefault("roll_history", []).append(
                {"decided_utc": pending["decided_utc"], "applied_utc": iso(now),
                 "effective_open_utc": pending["effective_open_utc"],
                 "from": old["label"], "to": pending["to"]["label"]})
            rows = read_roll(roll_path)
            for r in rows:
                if (r["to_label"] == pending["to"]["label"] and r["from_label"] == old["label"]
                        and not r["applied_utc"]):
                    r["applied_utc"] = iso(now)
            write_roll(roll_path, rows)
            json.dump(cfg, open(cfg_path, "w"), indent=2)
            print(f"applied roll at the {pending['effective_open_utc']} open: active is now "
                  f"{pending['to']['label']}; resolve the following contract before the next roll")
            return 0
        print(f"roll pending: {pending['from']['label']} -> {pending['to']['label']}, "
              f"effective {pending['effective_open_utc']} (now {iso(now)})")
        return 0

    if not nxt:
        print("no next contract configured; nothing to decide")
        return 0

    vol = volumes([os.path.join(a.dir, "live", "observed.csv"),
                   os.path.join(a.dir, "live", "next", "observed.csv")])

    rows, streak, last = [], 0, None
    for date, _o, _c, exp in sched:
        av, an = vol.get((date, active["label"]), [0.0, 0])
        nv, nn = vol.get((date, nxt["label"]), [0.0, 0])
        if an == 0 and nn == 0:
            continue
        complete = an >= exp and nn >= exp   # BOTH contracts complete for this session
        rows.append((date, av, nv, complete, an, nn))
        if complete and nv > av > 0:
            streak += 1
            last = date
        elif complete:
            streak = 0

    decision = None
    if streak >= 2:
        decision = "volume"
    else:
        for date, av, nv, complete, an, nn in rows:
            if fallback and complete and date >= fallback:
                decision, last = "fallback", date
                break

    for date, av, nv, complete, an, nn in rows[-6:]:
        print(f"  {date}  {active['label']} {av:,.0f} ({an} bars)  {nxt['label']} {nv:,.0f} "
              f"({nn} bars)  {'complete' if complete else 'INCOMPLETE'}")
    print(f"  fallback date: {fallback or 'none'}")
    if decision is None:
        print("no roll yet: the two complete-session rule and the fallback date have not fired")
        return 0

    eff, eff_date = None, None
    for date, o, _c, _e in sched:
        if o > now:
            eff, eff_date = o, date
            break
    if eff is None:
        print("roll due but no future session open to apply it")
        return 0

    if last is None:
        print("roll condition met but no session recorded")
        return 0
    av, an = vol.get((last, active["label"]), [0.0, 0])
    nv, nn = vol.get((last, nxt["label"]), [0.0, 0])
    print(f"ROLL DECIDED ({decision}) on complete session {last}: {active['label']} {av:,.0f} vs "
          f"{nxt['label']} {nv:,.0f}; effective at the {eff_date} open {iso(eff)}")
    if not a.apply:
        print("(dry run; pass --apply to record it)")
        return 0

    cfg["pending_roll"] = {"decided_utc": iso(now), "effective_open_utc": iso(eff),
                           "effective_trade_date": eff_date, "trigger": decision,
                           "session": last, "from": active, "to": nxt}
    json.dump(cfg, open(cfg_path, "w"), indent=2)
    rows = read_roll(roll_path)
    rows.append({"decided_utc": iso(now), "trigger": decision, "session": last,
                 "from_label": active["label"], "from_con_id": active["con_id"],
                 "from_volume": int(av), "to_label": nxt["label"], "to_con_id": nxt["con_id"],
                 "to_volume": int(nv), "effective_open_utc": iso(eff), "applied_utc": "",
                 "note": "pending: contract switches at the next session open"})
    write_roll(roll_path, rows)
    print(f"recorded; the active contract stays {active['label']} until {iso(eff)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
