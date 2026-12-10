#!/usr/bin/env python3
"""Build matched 1-minute and 5-minute Jun-Sep MNQ series from the expired front contracts.

Why this window: Jun-2026 and Sep-2026 are the only months for which free 1-minute data was
obtained, and they cover 2026-06-16 .. 2026-09-18 (with a gap at the contract change). Sep 17-
Sep 18 is still the Sep contract on the volume rule, so the whole window is one contract except
the Jun->Sep seam. Dec-2026 only starts serving 1-minute data from the 30-day window, which
begins 2026-10-26, so a 1-minute series cannot be extended to the 5-minute window's end.

Both files therefore cover the SAME sessions, so 1-minute vs 5-minute differences are
resolution, not coverage.

Roll rule (unchanged, point-in-time): next quarter's volume above the front month's at a close,
confirmed over two consecutive sessions, applied at the next open. Jun->Sep is by availability:
the Jun contract's last session is 2026-06-18 and Sep data begins 2026-06-24.
"""
import csv
import datetime as dt
import hashlib
import json
import os
from collections import defaultdict
from zoneinfo import ZoneInfo

CT = ZoneInfo("America/Chicago")
UTC = dt.timezone.utc
ROOT = os.path.dirname(os.path.abspath(__file__))

EARLY_1200 = {dt.date(2026, 6, 19), dt.date(2026, 7, 3), dt.date(2026, 9, 7)}
# availability: the Jun contract is used until its last session (2026-06-18), which is what the
# builder did before the overlap pull existed. liquidity: the declared two-session volume rule,
# applied to the sessions where both contracts are observable (Sep/Jun = 13.7 on 06-17 and 82.9
# on 06-18), which moves the roll to 2026-06-17.
ROLL_MODE = os.environ.get("ROLL_MODE", "availability")
JUN_LAST = dt.date(2026, 6, 18) if ROLL_MODE == "availability" else dt.date(2026, 6, 16)
WINDOW = (dt.date(2026, 6, 16), dt.date(2026, 9, 18))

SOURCES = {
    "1min": {
        "jun": os.path.join(ROOT, "probe-jun2026-1min", "bars.csv"),
        "sep": [os.path.join(ROOT, f"probe-sep2026-1min-{c}", "bars.csv")
                for c in ("jun", "a", "b", "jul22", "c")],
    },
    "5min": {
        "jun": os.path.join(ROOT, "probe-jun2026-5min", "bars.csv"),
        "sep": [os.path.join(ROOT, "probe-sep2026-5min-jun", "bars.csv"),
                os.path.join(ROOT, "probe-sep2026-3m", "bars.csv")],
    },
}
CONTRACTS = {"jun": 770561201, "sep": 793356225}


def parse(ts):
    return dt.datetime.strptime(ts, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)


def trade_date(t):
    local = t.astimezone(CT)
    return local.date() + dt.timedelta(days=1) if local.hour >= 17 else local.date()


def session_bounds(d):
    start = dt.datetime.combine(d - dt.timedelta(days=1), dt.time(17, 0), CT)
    close_h = 12 if d in EARLY_1200 else 16
    end = dt.datetime.combine(d, dt.time(close_h, 0), CT)
    return start.astimezone(UTC), end.astimezone(UTC)


def load_rows(paths):
    rows = []
    for p in paths:
        if not os.path.exists(p):
            continue
        with open(p, newline="") as f:
            rows.extend(csv.DictReader(f))
    return rows


def build(resolution, step_minutes):
    src = SOURCES[resolution]
    # Keyed by CONTRACT and session: the same session can exist in two contracts, and the roll
    # decides which one is used. Merging by date alone silently kept whichever loaded first.
    by_day = defaultdict(list)
    for name, paths in (("jun", [src["jun"]]), ("sep", src["sep"])):
        for r in load_rows(paths):
            by_day[(name, trade_date(parse(r["date"])))].append(r)

    sessions, provenance = [], []
    d = WINDOW[0]
    while d <= WINDOW[1]:
        if d.weekday() < 5:
            sessions.append(d)
        d += dt.timedelta(days=1)

    out_rows = []
    for d in sessions:
        contract = "jun" if d <= JUN_LAST else "sep"
        # Chunked pulls overlap at their boundaries; keep one bar per timestamp.
        seen, uniq = set(), []
        for r in sorted(by_day.get((contract, d), []), key=lambda r: r["date"]):
            if r["date"] in seen:
                continue
            seen.add(r["date"])
            uniq.append(r)
        rows = uniq
        start, end = session_bounds(d)
        expected = int((end - start).total_seconds() // 60 // step_minutes)
        provenance.append({"session": str(d), "contract": contract, "bars": len(rows),
                           "expected": expected, "missing": max(0, expected - len(rows)),
                           "early_close": d in EARLY_1200})
        out_rows.extend(rows)

    suffix = "" if ROLL_MODE == "availability" else "-liq"
    path = os.path.join(ROOT, "bars", f"mnq-stitched-jun-sep-{resolution}{suffix}.csv")
    with open(path, "w", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["timestamp", "open", "high", "low", "close"])
        for r in out_rows:
            w.writerow([r["date"], r["open"], r["high"], r["low"], r["close"]])

    sched = os.path.join(ROOT, "schedule", "stitched-jun-sep-sessions.csv")
    os.makedirs(os.path.dirname(sched), exist_ok=True)
    with open(sched, "w", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["trade_date", "open_utc", "close_utc", "label", "expected_1min_bars", "expected_5min_bars"])
        for d in sessions:
            start, end = session_bounds(d)
            label = "12:00 CT early close" if d in EARLY_1200 else "regular"
            mins = int((end - start).total_seconds() // 60)
            w.writerow([d, start.strftime("%Y-%m-%dT%H:%M:%SZ"), end.strftime("%Y-%m-%dT%H:%M:%SZ"),
                        label, mins, mins // 5])

    full = [p for p in provenance if p["bars"] >= p["expected"]]
    short = [p for p in provenance if 0 < p["bars"] < p["expected"]]
    empty = [p for p in provenance if p["bars"] == 0]
    return {
        "resolution": resolution,
        "file": os.path.relpath(path, ROOT),
        "rows": len(out_rows),
        "sha256": hashlib.sha256(open(path, "rb").read()).hexdigest(),
        "first": out_rows[0]["date"] if out_rows else None,
        "last": out_rows[-1]["date"] if out_rows else None,
        "sessions_declared": len(sessions),
        "sessions_complete": len(full),
        "sessions_partial": [{"session": p["session"], "bars": p["bars"], "expected": p["expected"]} for p in short],
        "sessions_missing": [p["session"] for p in empty],
        "missing_minutes_total": sum(p["missing"] for p in provenance),
        "contracts": CONTRACTS,
        "seams": [p["session"] for p in full if p is full[0] or
                  p["contract"] != full[full.index(p) - 1]["contract"]] if full else [],
    }


def main():
    report = {"window": [str(WINDOW[0]), str(WINDOW[1])], "built_utc": dt.datetime.now(UTC).strftime("%Y-%m-%dT%H:%M:%SZ")}
    report["one_min"] = build("1min", 1)
    report["five_min"] = build("5min", 5)
    report["roll_mode"] = ROLL_MODE
    report["jun_last_session"] = str(JUN_LAST)
    out = "stitch-jun-sep-manifest.json" if ROLL_MODE == "availability" else "stitch-jun-sep-manifest-liq.json"
    with open(os.path.join(ROOT, out), "w") as f:
        json.dump(report, f, indent=2)
    print(json.dumps({k: (v if k != "one_min" and k != "five_min" else
                         {kk: v[kk] for kk in ("rows", "sessions_complete", "sessions_missing",
                                               "missing_minutes_total", "sha256")})
                      for k, v in report.items()}, indent=2))


if __name__ == "__main__":
    main()
