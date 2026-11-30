#!/usr/bin/env python3
"""Read-only GC bid/ask observation sampler.

Samples IBKR *delayed* top-of-book (market-data type 3) around the CRT entry and exit
windows, and appends one CSV row per attempt. It never submits, modifies or cancels an
order: the only subprocess it may spawn is `algotrader ibkr-quotes`, which is the
project's read-only diagnostic quote path.

Delayed-data time semantics
---------------------------
IBKR does not attach an exchange timestamp to delayed top-of-book ticks, and the delay
is not guaranteed to be exactly 15 minutes. A row therefore records:

  intended_market_utc          the instant we want to characterise (e.g. 02:00 ET entry)
  sample_at_utc                intended_market_utc + delay_offset (when we ask for the quote)
  receipt_utc                  when this sampler finished reading the quote
  market_time_estimate_utc     receipt_utc - delay_offset (a *nominal* estimate only)
  market_time_uncertainty_s    the width of the window the true quote time may fall in

Treat an observation as "the spread at some unknown instant in
[receipt - uncertainty, receipt]". Never join a row to a specific historical bar, and
never treat the receipt timestamp as the market time.

Commands
--------
  plan     write the observation instants for a date range from the UTC session schedule
  sample   run the plan (sleeping to each instant) or take a single --once reading

Exit status: 0 on success, 2 on a configuration error, 3 when the data entitlement is
missing (IBKR 354), 4 when every attempt in a window failed for a transient reason.
"""
from __future__ import annotations

import argparse
import csv
import datetime as dt
import os
import re
import subprocess
import sys
import time
from pathlib import Path
from zoneinfo import ZoneInfo

ET = ZoneInfo("America/New_York")
UTC = dt.timezone.utc

# The only CLI mode this tool is ever allowed to invoke. `tests/quote_sampler_test.py`
# asserts that nothing else is reachable.
QUOTE_SUBCOMMAND = "ibkr-quotes"

COLUMNS = [
    "key", "intended_market_utc", "planned_utc", "receipt_utc", "session_id", "symbol",
    "contract_id", "market_data_type", "bid", "ask", "last", "mid", "spread",
    "spread_ticks", "spread_bps", "quality", "note", "market_time_estimate_utc",
    "market_time_uncertainty_s", "applied_delay_offset_s", "attempt",
]

QUALITY_OK = "ok"
QUALITY_MISSING = "missing"
QUALITY_CROSSED = "crossed"
QUALITY_ZERO = "zero"
QUALITY_STALE = "stale"
QUALITY_ERROR = "error"

# Qualities that may be summarised as spread observations.
USABLE = {QUALITY_OK}


def utc_now() -> dt.datetime:
    return dt.datetime.now(UTC).replace(microsecond=0)


def iso(ts: dt.datetime) -> str:
    return ts.astimezone(UTC).strftime("%Y-%m-%dT%H:%M:%SZ")


def parse_iso(text: str) -> dt.datetime:
    return dt.datetime.strptime(text, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)


# --------------------------------------------------------------------------- quotes
QUOTE_LINE = re.compile(r"^Watchlist quote:\s*(?P<symbol>\S+)\s+type=(?P<type>[a-z-]+)\s*$")


def parse_quote_output(text: str) -> dict[str, object]:
    """Parse `algotrader ibkr-quotes` stdout into a dict.

    Returns {"symbol", "type", "bid", "ask", "last"} with None for absent fields.
    Raises ValueError when no quote header is present.
    """
    parsed: dict[str, object] = {"symbol": None, "type": None, "bid": None, "ask": None, "last": None}
    found_header = False
    for raw in text.splitlines():
        line = raw.strip()
        m = QUOTE_LINE.match(line)
        if m:
            parsed["symbol"] = m.group("symbol")
            parsed["type"] = m.group("type")
            found_header = True
            continue
        if "=" in line:
            name, _, value = line.partition("=")
            if name in ("bid", "ask", "last"):
                try:
                    parsed[name] = float(value)
                except ValueError:
                    parsed[name] = None
    if not found_header:
        raise ValueError("no 'Watchlist quote:' line in output")
    return parsed


def classify(quote: dict[str, object], tick_size: float, repeated: int, stale_repeats: int) -> tuple[str, str]:
    """Return (quality, note) for one parsed quote."""
    bid, ask = quote.get("bid"), quote.get("ask")
    if quote.get("type") in ("delayed-frozen", "frozen"):
        return QUALITY_STALE, f"market_data_type={quote.get('type')}"
    if bid is None or ask is None:
        return QUALITY_MISSING, "bid or ask absent"
    if bid <= 0 or ask <= 0:
        return QUALITY_ZERO, "non-positive price"
    if bid > ask:
        return QUALITY_CROSSED, "bid above ask"
    if bid == ask:
        return QUALITY_OK, "locked market"
    if stale_repeats > 0 and repeated >= stale_repeats:
        return QUALITY_STALE, f"identical quote {repeated + 1} consecutive samples"
    return QUALITY_OK, ""


def spread_fields(bid: float | None, ask: float | None, tick_size: float) -> dict:
    if bid is None or ask is None:
        return {"mid": None, "spread": None, "spread_ticks": None, "spread_bps": None}
    mid = (bid + ask) / 2.0
    spread = ask - bid
    return {
        "mid": round(mid, 6),
        "spread": round(spread, 6),
        "spread_ticks": round(spread / tick_size, 4) if tick_size > 0 else None,
        "spread_bps": round(spread / mid * 10000.0, 4) if mid > 0 else None,
    }


# --------------------------------------------------------------------------- CSV I/O
def existing_keys(path: Path) -> set[str]:
    if not path.exists():
        return set()
    keys: set[str] = set()
    with path.open(newline="") as fh:
        for row in csv.DictReader(fh):
            if row.get("key"):
                keys.add(row["key"])
    return keys


def append_row(path: Path, row: dict[str, object]) -> bool:
    """Append unless this key is already present. Returns True when a row was written."""
    path.parent.mkdir(parents=True, exist_ok=True)
    if row.get("key") and row["key"] in existing_keys(path):
        return False
    new_file = not path.exists()
    with path.open("a", newline="") as fh:
        writer = csv.DictWriter(fh, fieldnames=COLUMNS, extrasaction="ignore", lineterminator="\n")
        if new_file:
            writer.writeheader()
        writer.writerow(row)
    return True


# --------------------------------------------------------------------------- plan
def read_schedule(path: Path) -> list[tuple[str, dt.datetime, dt.datetime]]:
    sessions = []
    with path.open(newline="") as fh:
        for row in csv.DictReader(fh):
            sessions.append((row["session_id"], parse_iso(row["start_utc"]), parse_iso(row["end_utc"])))
    return sessions


def plan_instants(
    sessions: list[tuple[str, dt.datetime, dt.datetime]],
    first_day: dt.date,
    last_day: dt.date,
    entry_offsets=(480, 720, 960),   # candle endpoints: 02:00, 06:00, 10:00 ET
    pre_seconds: int = 300,
    post_seconds: int = 300,
    step_seconds: int = 60,
    exit_offsets=(3600, 7200, 10800, 14400),
    delay_offset: int = 900,
) -> list[tuple[str, dt.datetime, dt.datetime, str]]:
    """[(session_id, intended_market_utc, sample_at_utc, kind)] for a local-date span.

    Offsets are minutes from the declared session start, so the UTC arithmetic is
    daylight-saving neutral: the schedule already encodes the offset in force.

    Every instant here is the *intended market time* — the moment whose spread we want
    to represent. Because the data is delayed, the sample is taken `delay_offset`
    seconds later, and that is what gets written to the plan as `sample_at_utc`.
    """
    # One point per instant. An instant can be both an entry anchor and an earlier
    # candle's exit checkpoint (02:00 + 4h lands on 06:00), so resolve collisions by
    # priority instead of dropping the later event.
    priority = {"entry": 3, "pre-entry": 2, "exit-window": 1}
    points: dict[dt.datetime, tuple[str, str]] = {}

    def add(session_id: str, instant: dt.datetime, kind: str, start: dt.datetime, end: dt.datetime) -> None:
        if not (start <= instant < end):
            return
        current = points.get(instant)
        if current is None or priority[kind] > priority[current[1]]:
            points[instant] = (session_id, kind)

    for session_id, start, end in sessions:
        local_day = start.astimezone(ET).date()
        if not (first_day <= local_day <= last_day):
            continue
        for minutes in entry_offsets:
            anchor = start + dt.timedelta(minutes=minutes)
            for delta in range(-pre_seconds, post_seconds + 1, step_seconds):
                add(session_id, anchor + dt.timedelta(seconds=delta),
                    "entry" if delta >= 0 else "pre-entry", start, end)
            for delta in exit_offsets:
                add(session_id, anchor + dt.timedelta(seconds=delta), "exit-window", start, end)
    planned = []
    for instant, (sid, kind) in sorted(points.items()):
        planned.append((sid, instant, instant + dt.timedelta(seconds=delay_offset), kind))
    return planned


# --------------------------------------------------------------------------- sampling
def read_instrument(path: str) -> dict[str, str]:
    """con_id / tick_size from the instrument CSV; empty when unavailable."""
    try:
        with open(path, newline="") as fh:
            for row in csv.DictReader(fh):
                return {k: (row.get(k) or "") for k in ("symbol", "con_id", "tick_size")}
    except OSError:
        pass
    return {}


class Sampler:
    def __init__(self, args):
        self.args = args
        instrument = read_instrument(args.instruments)
        self.contract_id = instrument.get("con_id", "")
        if args.tick_size > 0:
            self.tick_size = args.tick_size
        else:
            try:
                self.tick_size = float(instrument.get("tick_size") or 0.0)
            except ValueError:
                self.tick_size = 0.0
        self.last_quote: tuple | None = None
        self.repeat = 0

    def run_once(self, attempt: int) -> tuple[str, str, int]:
        """Invoke the read-only quote client once. Returns (quote, stderr, returncode)."""
        cmd = [
            self.args.binary, QUOTE_SUBCOMMAND,
            "--instruments", self.args.instruments,
            "--port", str(self.args.port),
            "--account", self.args.account,
            "--client-id", str(self.args.client_id),
            "--market-data-type", "3",
            "--seconds", str(self.args.quote_seconds),
        ]
        try:
            proc = subprocess.run(cmd, capture_output=True, text=True, timeout=self.args.timeout)
        except subprocess.TimeoutExpired:
            return {}, "sampler timeout", 124
        return proc.stdout, proc.stderr, proc.returncode

    def observation(self, planned: dt.datetime | None, session_id: str, attempt: int,
                    intended: dt.datetime | None = None) -> dict[str, object]:
        receipt = utc_now()
        stdout, stderr, rc = self.run_once(attempt)
        row: dict[str, object] = {c: "" for c in COLUMNS}
        row["receipt_utc"] = iso(receipt)
        row["planned_utc"] = iso(planned) if planned else ""
        row["session_id"] = session_id
        row["attempt"] = attempt
        row["intended_market_utc"] = iso(intended) if intended else (iso(planned) if planned else "")
        row["market_time_uncertainty_s"] = self.args.delay_offset
        row["market_time_estimate_utc"] = iso(receipt - dt.timedelta(seconds=self.args.delay_offset))
        row["applied_delay_offset_s"] = self.args.delay_offset
        row["key"] = iso(planned) if planned else iso(receipt)
        row["contract_id"] = self.contract_id

        quote = {}
        if rc == 0:
            try:
                quote = parse_quote_output(stdout)
            except ValueError:
                quote = {}
        if not quote:
            detail = (stderr or stdout or "no output").strip().splitlines()
            row["quality"] = QUALITY_ERROR
            row["note"] = (detail[-1] if detail else "unknown error")[:200]
            return row

        pair = (quote.get("bid"), quote.get("ask"))
        self.repeat = self.repeat + 1 if pair == self.last_quote else 0
        self.last_quote = pair

        quality, note = classify(quote, self.tick_size, self.repeat, self.args.stale_repeats)
        row.update(spread_fields(quote.get("bid"), quote.get("ask"), self.tick_size))
        row["symbol"] = quote.get("symbol") or ""
        row["market_data_type"] = quote.get("type") or ""
        row["bid"] = quote.get("bid") if quote.get("bid") is not None else ""
        row["ask"] = quote.get("ask") if quote.get("ask") is not None else ""
        row["last"] = quote.get("last") if quote.get("last") is not None else ""
        row["quality"] = quality
        row["note"] = note
        return row

    def sample_with_retry(self, planned, session_id, intended=None) -> dict[str, object]:
        last: dict[str, object] | None = None
        for attempt in range(1, self.args.retries + 1):
            row = self.observation(planned, session_id, attempt, intended)
            if row["quality"] != QUALITY_ERROR:
                return row
            last = row
            if "354" in row["note"] or "not subscribed" in row["note"].lower():
                return row  # entitlement problem: retrying cannot help
            if attempt < self.args.retries:
                time.sleep(self.args.backoff * attempt)
        return last if last is not None else {c: "" for c in COLUMNS}


def cmd_sample(args) -> int:
    sampler = Sampler(args)
    out = Path(args.out)
    keys = existing_keys(out)
    entitlement_missing = False

    if args.once:
        row = sampler.sample_with_retry(None, args.session_label)
        if row["key"] not in keys:
            append_row(out, row)
            keys.add(row["key"])
        print(f"{row['receipt_utc']} {row['quality']:8s} bid={row['bid']} ask={row['ask']} "
              f"spread_ticks={row['spread_ticks']} bps={row['spread_bps']} {row['note']}")
        return 3 if (row["quality"] == QUALITY_ERROR and "354" in row["note"]) else 0

    plan_path = Path(args.plan)
    with plan_path.open(newline="") as fh:
        items = []
        for r in csv.DictReader(fh):
            sample_at = r.get("sample_at_utc") or r["instant_utc"]  # older plans have one column
            intended = r.get("intended_market_utc") or sample_at
            items.append((r["session_id"], parse_iso(intended), parse_iso(sample_at), r["kind"]))

    failures = 0
    sampled = 0
    for session_id, intended, sample_at, kind in items:
        wait = (sample_at - utc_now()).total_seconds()
        if wait < -args.late_grace:
            continue
        if wait > 0:
            time.sleep(wait)
        row = sampler.sample_with_retry(sample_at, session_id, intended)
        if kind:
            row["note"] = f"{kind}: {row['note']}" if row["note"] else kind
        if row["key"] in keys:
            continue
        append_row(out, row)
        keys.add(row["key"])
        sampled += 1
        if row["quality"] == QUALITY_ERROR:
            failures += 1
            if "354" in row["note"]:
                entitlement_missing = True
                break
        print(f"{row['receipt_utc']} {kind:11s} {row['quality']:8s} {row['note'][:60]}")
    if entitlement_missing:
        return 3
    if sampled and failures == sampled:
        return 4
    return 0


def cmd_plan(args) -> int:
    sessions = read_schedule(Path(args.schedule))
    instants = plan_instants(
        sessions,
        dt.date.fromisoformat(args.first_day),
        dt.date.fromisoformat(args.last_day),
        step_seconds=args.step,
        pre_seconds=args.pre,
        post_seconds=args.post,
        delay_offset=args.delay_offset,
    )
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    with out.open("w", newline="") as fh:
        writer = csv.writer(fh, lineterminator="\n")
        writer.writerow(["session_id", "intended_market_utc", "sample_at_utc", "local_et", "kind"])
        for session_id, intended, sample_at, kind in instants:
            writer.writerow([session_id, iso(intended), iso(sample_at),
                             intended.astimezone(ET).strftime("%Y-%m-%d %H:%M ET"), kind])
    print(f"{len(instants)} instants -> {out}")
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="Read-only GC bid/ask observation sampler (delayed data).")
    sub = p.add_subparsers(dest="command", required=True)

    pl = sub.add_parser("plan", help="write observation instants from the UTC session schedule")
    pl.add_argument("--schedule", required=True)
    pl.add_argument("--from", dest="first_day", required=True)
    pl.add_argument("--to", dest="last_day", required=True)
    pl.add_argument("--step", type=int, default=60, help="seconds between samples inside a window")
    pl.add_argument("--pre", type=int, default=300, help="seconds before each entry instant")
    pl.add_argument("--post", type=int, default=300, help="seconds after each entry instant")
    pl.add_argument("--delay-offset", type=int, default=900,
                    help="seconds after the intended market time at which to sample (delayed data)")
    pl.add_argument("--out", required=True)
    pl.set_defaults(func=cmd_plan)

    sp = sub.add_parser("sample", help="sample quotes for a plan, or once")
    sp.add_argument("--binary", default="./build/ibkr/algotrader")
    sp.add_argument("--instruments", required=True)
    sp.add_argument("--port", type=int, default=4002)
    sp.add_argument("--account", required=True)
    sp.add_argument("--client-id", type=int, default=91)
    sp.add_argument("--tick-size", type=float, default=0.0, help="0 = read from the instrument CSV")
    sp.add_argument("--out", required=True)
    sp.add_argument("--plan", help="CSV from the plan command")
    sp.add_argument("--once", action="store_true", help="take a single reading now")
    sp.add_argument("--quote-seconds", type=int, default=4)
    sp.add_argument("--timeout", type=int, default=45)
    sp.add_argument("--retries", type=int, default=3)
    sp.add_argument("--backoff", type=int, default=5)
    sp.add_argument("--stale-repeats", type=int, default=6)
    sp.add_argument("--delay-offset", type=int, default=900,
                    help="nominal publication delay; market time is estimated as receipt minus this")
    sp.add_argument("--late-grace", type=int, default=90)
    sp.add_argument("--session-label", default="manual")
    sp.set_defaults(func=cmd_sample)
    return p


def main(argv=None) -> int:
    args = build_parser().parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
