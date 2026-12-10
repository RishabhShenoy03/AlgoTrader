#!/usr/bin/env python3
"""Build a SYNTHETIC observation file from recorded bars, for exercising the pipeline.

This is not evidence about the feed. It models a poll every `--cadence` seconds where the newest
bar available at a poll is the one whose interval ended at least `--delay` seconds earlier, and
stamps `observed_utc` at the poll that would first have delivered it. That is exactly the
structure the live collector produces, so the analysis code can be tested without waiting for
real sessions - but the timestamps here are generated, and every row says so.

Live receipts come from scripts/mnq_shadow_collect.py and are never generated.
"""
import argparse
import csv
import datetime as dt
import os
import sys

UTC = dt.timezone.utc


def load_bars(path):
    rows = []
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            ts = r["date"] if "date" in r else r["timestamp"]
            t = dt.datetime.strptime(ts, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)
            rows.append((int(t.timestamp()), r))
    rows.sort()
    return rows


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--bars", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--cadence", type=int, default=300)
    ap.add_argument("--delay", type=int, default=600)
    ap.add_argument("--contract", default="MNQ-2026-12")
    ap.add_argument("--con-id", default="815824267")
    a = ap.parse_args()

    bars = load_bars(a.bars)
    out = []
    for mts, r in bars:
        available = mts + 60 + a.delay          # the bar's close exists, then the feed lag
        # The first poll boundary at or after `available`.
        observed = ((available + a.cadence - 1) // a.cadence) * a.cadence
        out.append(
            {
                "market_ts": dt.datetime.fromtimestamp(mts, UTC).strftime("%Y-%m-%dT%H:%M:%SZ"),
                "observed_utc": dt.datetime.fromtimestamp(observed, UTC).strftime("%Y-%m-%dT%H:%M:%SZ"),
                "poll_start_utc": dt.datetime.fromtimestamp(observed - 2, UTC).strftime("%Y-%m-%dT%H:%M:%SZ"),
                "poll_end_utc": dt.datetime.fromtimestamp(observed, UTC).strftime("%Y-%m-%dT%H:%M:%SZ"),
                "observed_lag_s": observed - mts,
                "nominal_delay_s": a.delay,
                "contract": a.contract,
                "con_id": a.con_id,
                "source": "synthetic_cadence_model",
                "open": r["open"],
                "high": r["high"],
                "low": r["low"],
                "close": r["close"],
                "volume": r.get("volume", ""),
            }
        )
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    with open(a.out, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(out[0]), lineterminator="\n")
        w.writeheader()
        w.writerows(out)
    print(f"{len(out)} synthetic observations, cadence {a.cadence}s, delay {a.delay}s -> {a.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
