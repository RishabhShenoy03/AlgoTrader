#!/usr/bin/env python3
"""Delayed observation collector for the MNQ shadow test.

Pulls 1-minute bars and records the WALL-CLOCK instant each bar was first seen by this process.
That timestamp is the only thing here that is an observation; the feed delay is not observable
from a historical-bar API, so it is recorded separately as a nominal assumption and never added
to a market time and called a receipt.

First-seen wins: a bar already in the file keeps its original receipt, so a re-pull or a restart
cannot relabel it. Bars that never arrive simply stay absent, which is what the analysis reports.

Read-only: this invokes `ibkr-history`, which requests historical bars and writes a CSV. No
orders, no subscriptions, no account changes.
"""
import argparse
import csv
import datetime as dt
import json
import os
import shutil
import subprocess
import sys
import tempfile

UTC = dt.timezone.utc
REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BINARY = os.path.join(REPO, "build", "ibkr", "algotrader")
LIBPATH = os.path.expanduser("~/.local/share/algotrader/build-deps/usr/lib/aarch64-linux-gnu")

FIELDS = [
    "market_ts",
    "observed_utc",
    "poll_start_utc",
    "poll_end_utc",
    "observed_lag_s",
    "nominal_delay_s",
    "contract",
    "con_id",
    "source",
    "open",
    "high",
    "low",
    "close",
    "volume",
]


def now_iso() -> str:
    return dt.datetime.now(UTC).strftime("%Y-%m-%dT%H:%M:%SZ")


def read_observed(path: str) -> dict[tuple[str, str], dict]:
    """Keyed by (contract, market_ts). A minute belongs to one contract: after a roll the same
    minute exists for the old and the new contract, and a market_ts-only key would silently drop
    the new contract's bar as if it were already seen."""
    if not os.path.exists(path):
        return {}
    with open(path, newline="") as f:
        return {(r.get("contract", ""), r["market_ts"]): r for r in csv.DictReader(f)}


def pull(instruments: str, outdir: str, duration: str, port: int, account: str, client_id: int,
         end_time: str = "") -> tuple[int, str]:
    env = dict(os.environ, LD_LIBRARY_PATH=LIBPATH)
    cmd = [
        BINARY,
        "ibkr-history",
        "--instruments",
        instruments,
        "--port",
        str(port),
        "--account",
        account,
        "--client-id",
        str(client_id),
        "--timeout",
        "90",
        "--duration",
        duration,
        "--bar-size",
        "1 min",
        "--extended-hours",
        "--output",
        outdir,
    ]
    if end_time:
        cmd[cmd.index("--output"):cmd.index("--output")] = ["--end-time", end_time]
    p = subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=240)
    return p.returncode, (p.stdout + p.stderr).strip().splitlines()[-1] if (p.stdout or p.stderr) else ""


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--instruments", required=True, help="instrument CSV with the contract's con_id")
    ap.add_argument("--out", required=True, help="directory holding observed.csv and polls.csv")
    ap.add_argument("--contract", required=True, help="contract label, e.g. MNQ-2026-12")
    ap.add_argument("--con-id", required=True)
    ap.add_argument("--duration", default="1 D")
    ap.add_argument("--end-time", default="",
                    help='backfill only: IBKR end time, e.g. "20261227-22:50:00" (UTC, YYYYMMDD-HH:MM:SS)')
    ap.add_argument("--nominal-delay-s", type=int, default=600, help="assumed feed delay; an assumption, not a measurement")
    ap.add_argument("--port", type=int, default=4002)
    ap.add_argument("--account", default="DUR336102")
    ap.add_argument("--client-id", type=int, default=91)
    a = ap.parse_args()

    os.makedirs(a.out, exist_ok=True)
    observed_path = os.path.join(a.out, "observed.csv")
    polls_path = os.path.join(a.out, "polls.csv")
    existing = read_observed(observed_path)

    poll_start = now_iso()
    tmp = tempfile.mkdtemp(prefix="pull-", dir=a.out)
    rc, tail = pull(a.instruments, tmp, a.duration, a.port, a.account, a.client_id, a.end_time)
    poll_end = now_iso()
    bars_file = os.path.join(tmp, "bars.csv")
    new_rows, bars_in_pull, newest_market = [], 0, ""
    if rc == 0 and os.path.exists(bars_file):
        with open(bars_file, newline="") as f:
            for r in csv.DictReader(f):
                bars_in_pull += 1
                mts = r["date"] if "date" in r else r["timestamp"]
                if (a.contract, mts) in existing:
                    continue  # first-seen wins: never relabel a bar
                observed = poll_end  # it is definitely seen by the time the pull returned
                obs_epoch = dt.datetime.strptime(observed, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC).timestamp()
                m_epoch = dt.datetime.strptime(mts, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC).timestamp()
                new_rows.append(
                    {
                        "market_ts": mts,
                        "observed_utc": observed,
                        "poll_start_utc": poll_start,
                        "poll_end_utc": poll_end,
                        "observed_lag_s": int(obs_epoch - m_epoch),
                        "nominal_delay_s": a.nominal_delay_s,
                        "contract": a.contract,
                        "con_id": a.con_id,
                        "source": "delayed_historical",
                        "open": r["open"],
                        "high": r["high"],
                        "low": r["low"],
                        "close": r["close"],
                        "volume": r.get("volume", ""),
                    }
                )
                newest_market = max(newest_market, mts)
    shutil.rmtree(tmp, ignore_errors=True)

    if new_rows:
        write_header = not os.path.exists(observed_path)
        with open(observed_path, "a", newline="") as f:
            w = csv.DictWriter(f, fieldnames=FIELDS, lineterminator="\n")
            if write_header:
                w.writeheader()
            w.writerows(sorted(new_rows, key=lambda r: r["market_ts"]))

    poll = {
        "poll_start_utc": poll_start,
        "poll_end_utc": poll_end,
        "rc": rc,
        "bars_in_pull": bars_in_pull,
        "new_bars": len(new_rows),
        "newest_market_ts": newest_market,
        "contract": a.contract,
        "detail": tail[:200].replace("\n", " "),
    }
    write_header = not os.path.exists(polls_path)
    with open(polls_path, "a", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(poll), lineterminator="\n")
        if write_header:
            w.writeheader()
        w.writerow(poll)
    print(json.dumps(poll))
    return 0 if rc == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
