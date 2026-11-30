#!/usr/bin/env python3
"""Unit tests for scripts/gc_quote_sampler.py using synthetic quote events.

Standalone: no pytest, no network, no IBKR connection. Exit code 0 == all checks passed.
"""
import csv
import datetime as dt
import importlib.util
import io
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MODULE_PATH = ROOT / "scripts" / "gc_quote_sampler.py"

spec = importlib.util.spec_from_file_location("gc_quote_sampler", MODULE_PATH)
S = importlib.util.module_from_spec(spec)
spec.loader.exec_module(S)

failures = []


def check(ok, what):
    if not ok:
        failures.append(what)


def near(a, b, what, tol=1e-6):
    check(a is not None and abs(a - b) <= tol, f"{what} (got {a}, want {b})")


GOOD = """Watchlist quote: GC type=delayed
bid=3685.8
ask=3686.7
last=3685.8
Diagnostic only: prices may be delayed/frozen; no orders or strategy signals.
"""


def test_parse():
    q = S.parse_quote_output(GOOD)
    check(q["symbol"] == "GC" and q["type"] == "delayed", "symbol and type parsed")
    near(q["bid"], 3685.8, "bid parsed")
    near(q["ask"], 3686.7, "ask parsed")
    near(q["last"], 3685.8, "last parsed")

    only_bid = "Watchlist quote: GC type=delayed\nbid=1.0\n"
    q2 = S.parse_quote_output(only_bid)
    check(q2["ask"] is None, "absent ask stays None")

    try:
        S.parse_quote_output("Error: IBKR error 354: not subscribed\n")
        check(False, "missing quote header must raise")
    except ValueError:
        pass


def test_quality():
    tick = 0.1
    check(S.classify({"type": "delayed", "bid": 10.0, "ask": 10.1}, tick, 0, 6)[0] == S.QUALITY_OK, "normal spread ok")
    check(S.classify({"type": "delayed", "bid": 10.1, "ask": 10.0}, tick, 0, 6)[0] == S.QUALITY_CROSSED, "crossed rejected")
    check(S.classify({"type": "delayed", "bid": 0.0, "ask": 10.0}, tick, 0, 6)[0] == S.QUALITY_ZERO, "zero rejected")
    check(S.classify({"type": "delayed", "bid": None, "ask": 10.0}, tick, 0, 6)[0] == S.QUALITY_MISSING, "missing rejected")
    check(S.classify({"type": "delayed-frozen", "bid": 10.0, "ask": 10.1}, tick, 0, 6)[0] == S.QUALITY_STALE,
          "frozen type is stale")
    check(S.classify({"type": "delayed", "bid": 10.0, "ask": 10.1}, tick, 5, 6)[0] == S.QUALITY_OK,
          "repeat below threshold stays ok")
    check(S.classify({"type": "delayed", "bid": 10.0, "ask": 10.1}, tick, 6, 6)[0] == S.QUALITY_STALE,
          "repeat at threshold is stale")
    quality, note = S.classify({"type": "delayed", "bid": 10.0, "ask": 10.0}, tick, 0, 6)
    check(quality == S.QUALITY_OK and "locked" in note, "locked market kept but noted")
    check(S.QUALITY_OK in S.USABLE and S.QUALITY_STALE not in S.USABLE, "only ok rows count as usable")


def test_spread_fields():
    f = S.spread_fields(3685.8, 3686.7, 0.1)
    near(f["spread"], 0.9, "spread in price")
    near(f["spread_ticks"], 9.0, "spread in ticks")
    near(f["spread_bps"], 0.9 / 3686.25 * 10000.0, "spread in bps", 1e-3)
    empty = S.spread_fields(None, 10.0, 0.1)
    check(empty["spread"] is None and empty["spread_bps"] is None, "absent quote yields no spread")


def schedule_file(tmp: Path, rows):
    path = tmp / "schedule.csv"
    with path.open("w", newline="\n") as fh:
        fh.write("session_id,start_utc,end_utc\n")
        for sid, start, end in rows:
            fh.write(f"{sid},{start},{end}\n")
    return path


def test_plan_dst():
    """Entry instants are minutes from the session start, so they follow the UTC offset."""
    with tempfile.TemporaryDirectory() as tmpdir:
        tmp = Path(tmpdir)
        # 2026-10-29 opens under EDT (22:00Z), 2026-11-01 under EST (23:00Z): DST ends 11-01.
        path = schedule_file(tmp, [
            ("2026-10-29", "2026-10-29T22:00:00Z", "2026-10-30T21:00:00Z"),
            ("2026-11-01", "2026-11-01T23:00:00Z", "2026-11-02T22:00:00Z"),
        ])
        sessions = S.read_schedule(path)
        instants = S.plan_instants(sessions, dt.date(2026, 10, 29), dt.date(2026, 11, 1),
                                   pre_seconds=0, post_seconds=0, step_seconds=60)
        by_kind = [(sid, intended, sample_at) for sid, intended, sample_at, kind in instants if kind == "entry"]
        first = [(i, sam) for s, i, sam in by_kind if s == "2026-10-29"]
        second = [(i, sam) for s, i, sam in by_kind if s == "2026-11-01"]
        check(len(first) == 3 and len(second) == 3, "three entry instants per session")
        check(S.iso(first[0][0]) == "2026-10-30T06:00:00Z", f"EDT 02:00 ET entry (got {S.iso(first[0][0])})")
        check(S.iso(second[0][0]) == "2026-11-02T07:00:00Z", f"EST 02:00 ET entry (got {S.iso(second[0][0])})")
        check(first[0][0].astimezone(S.ET).strftime("%H:%M") == "02:00", "EDT entry is 02:00 local")
        check(second[0][0].astimezone(S.ET).strftime("%H:%M") == "02:00", "EST entry is 02:00 local")
        # the sample is requested a delay after the intended market time, in both regimes
        check((first[0][1] - first[0][0]).total_seconds() == 900, "EDT sample offset applied")
        check((second[0][1] - second[0][0]).total_seconds() == 900, "EST sample offset applied")
        check(first[0][1].astimezone(S.ET).strftime("%H:%M") == "02:15", "EDT sampling happens at 02:15 ET")
        check(second[0][1].astimezone(S.ET).strftime("%H:%M") == "02:15", "EST sampling happens at 02:15 ET")


def test_plan_window_and_filter():
    with tempfile.TemporaryDirectory() as tmpdir:
        tmp = Path(tmpdir)
        path = schedule_file(tmp, [
            ("2026-09-21", "2026-09-21T22:00:00Z", "2026-09-22T21:00:00Z"),
            ("2026-09-22", "2026-09-22T22:00:00Z", "2026-09-23T21:00:00Z"),
        ])
        sessions = S.read_schedule(path)
        only = S.plan_instants(sessions, dt.date(2026, 9, 22), dt.date(2026, 9, 22),
                               pre_seconds=120, post_seconds=120, step_seconds=60)
        check(all(sid == "2026-09-22" for sid, _, _, _ in only), "date filter keeps only requested session")
        kinds = {kind for _, _, _, kind in only}
        check("pre-entry" in kinds and "entry" in kinds and "exit-window" in kinds, "all window kinds present")
        times = [sam for _, _, sam, _ in only]
        check(times == sorted(times), "instants are ordered")
        check(len(set(times)) == len(times), "instants are unique")
        # every *intended* instant must fall inside its declared session
        start = dt.datetime(2026, 9, 22, 22, tzinfo=dt.timezone.utc)
        end = dt.datetime(2026, 9, 23, 21, tzinfo=dt.timezone.utc)
        check(all(start <= intended <= end for _, intended, _, _ in only), "instants stay inside the session")
        # sampling may legitimately land after the intended instant, so allow the offset
        check(all(start <= sam <= end + dt.timedelta(seconds=900) for sam in times),
              "sample instants stay within the session plus the delay")


def build_args(**over):
    args = dict(
        binary="/bin/true", instruments="inst.csv", port=4002, account="DU0000000",
        client_id=91, tick_size=0.1, out="/tmp/unused.csv", plan=None, once=True,
        quote_seconds=4, timeout=45, retries=3, backoff=0, stale_repeats=6,
        delay_offset=900, late_grace=90, session_label="test",
    )
    args.update(over)
    return type("Args", (), args)()


def test_timestamp_semantics():
    orig = S.subprocess.run
    S.subprocess.run = lambda *a, **k: type("P", (), {"stdout": GOOD, "stderr": "", "returncode": 0})()
    try:
        sampler = S.Sampler(build_args())
        row = sampler.observation(None, "s", 1)
    finally:
        S.subprocess.run = orig
    receipt = S.parse_iso(row["receipt_utc"])
    estimate = S.parse_iso(row["market_time_estimate_utc"])
    check((receipt - estimate).total_seconds() == 900, "market-time estimate is receipt minus delay offset")
    check(row["intended_market_utc"] == "", "unplanned sample records no intended market time")
    check(int(row["applied_delay_offset_s"]) == 900, "applied offset is recorded per row")
    check(int(row["market_time_uncertainty_s"]) == 900, "uncertainty is recorded, not hidden")
    check(row["quality"] == S.QUALITY_OK, "good quote classified ok")
    check(row["key"] == row["receipt_utc"], "unplanned sample keys on receipt time")


def test_retry_recovers_after_transient_failure():
    calls = {"n": 0}

    def fake_run(*a, **k):
        calls["n"] += 1
        if calls["n"] == 1:
            return type("P", (), {"stdout": "", "stderr": "Error: IBKR error 2103: farm broken", "returncode": 1})()
        return type("P", (), {"stdout": GOOD, "stderr": "", "returncode": 0})()

    orig = S.subprocess.run
    S.subprocess.run = fake_run
    try:
        sampler = S.Sampler(build_args())
        row = sampler.sample_with_retry(None, "s")
    finally:
        S.subprocess.run = orig
    check(calls["n"] == 2, "transient error retried once")
    check(row["quality"] == S.QUALITY_OK and row["attempt"] == 2, "second attempt recorded as the observation")


def test_entitlement_error_is_not_retried():
    calls = {"n": 0}

    def fake_run(*a, **k):
        calls["n"] += 1
        return type("P", (), {"stdout": "", "stderr": "Error: IBKR error 354: Requested market data is not subscribed", "returncode": 1})()

    orig = S.subprocess.run
    S.subprocess.run = fake_run
    try:
        sampler = S.Sampler(build_args())
        row = sampler.sample_with_retry(None, "s")
    finally:
        S.subprocess.run = orig
    check(calls["n"] == 1, "entitlement failure is not retried")
    check(row["quality"] == S.QUALITY_ERROR, "error row retained for diagnosis")


def test_duplicate_prevention():
    with tempfile.TemporaryDirectory() as tmpdir:
        out = Path(tmpdir) / "quotes.csv"
        row = {c: "" for c in S.COLUMNS}
        row.update({"key": "2026-11-30T06:00:00Z", "receipt_utc": "2026-11-30T06:00:02Z",
                    "quality": "ok", "bid": 1.0, "ask": 1.1})
        check(S.append_row(out, row) is True, "first append writes")
        check(S.append_row(out, {**row, "receipt_utc": "2026-11-30T06:00:09Z"}) is False,
              "duplicate key is rejected at the storage layer")
        S.append_row(out, {**row, "key": "2026-11-30T06:00:01Z"})
        keys = S.existing_keys(out)
        check(keys == {"2026-11-30T06:00:00Z", "2026-11-30T06:00:01Z"}, "existing keys recovered after restart")
        rows = list(csv.DictReader(out.open()))
        check(len(rows) == 2, "only one header row across appends")

        # a restarted process must skip a planned instant it already recorded
        check("2026-11-30T06:00:00Z" in keys, "restart sees the earlier observation")


def test_restart_resumes_without_duplicates():
    """A restart mid-plan must continue from the remaining instants only."""
    with tempfile.TemporaryDirectory() as tmpdir:
        out = Path(tmpdir) / "quotes.csv"
        base = dt.datetime(2026, 11, 30, 7, 0, tzinfo=dt.timezone.utc)
        instants = [base + dt.timedelta(minutes=15 * i) for i in range(3)]

        def row_for(instant):
            return {**{c: "" for c in S.COLUMNS},
                    "key": S.iso(instant), "planned_utc": S.iso(instant),
                    "receipt_utc": S.iso(instant), "quality": "ok"}

        for instant in instants[:2]:   # first run, interrupted after two rows
            S.append_row(out, row_for(instant))

        keys = S.existing_keys(out)    # restart re-reads what already exists
        appended = 0
        for instant in instants:
            if S.iso(instant) in keys:
                continue
            if S.append_row(out, row_for(instant)):
                appended += 1
                keys.add(S.iso(instant))
        check(appended == 1, "restart appends only the unfinished instant")
        check(len(list(csv.DictReader(out.open()))) == 3, "no duplicate rows after restart")
        check(len(keys) == 3, "key set covers the whole plan")


def test_only_quote_subcommand_reachable():
    source = MODULE_PATH.read_text()
    check(S.QUOTE_SUBCOMMAND == "ibkr-quotes", "sampler uses the read-only quote mode")
    for forbidden in ("ibkr-buy", "ibkr-sell", "ibkr-cancel", "ibkr-paper", "--execute",
                      "--enable-orders", "placeOrder", "cancelOrder"):
        check(forbidden not in source, f"sampler source must not reference {forbidden}")
    check(source.count("subprocess.run") >= 1, "sampling goes through one subprocess call")


def main():
    for fn in (test_parse, test_quality, test_spread_fields, test_plan_dst, test_plan_window_and_filter,
               test_timestamp_semantics, test_retry_recovers_after_transient_failure,
               test_entitlement_error_is_not_retried, test_duplicate_prevention,
               test_restart_resumes_without_duplicates, test_only_quote_subcommand_reachable):
        fn()
    if failures:
        for f in failures:
            print("FAILED:", f, file=sys.stderr)
        print(f"{len(failures)} quote-sampler check(s) failed", file=sys.stderr)
        return 1
    print("Quote sampler: parsing, spread maths, qualifiers, DST planning, retries, dedupe and order-safety passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
