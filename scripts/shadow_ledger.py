#!/usr/bin/env python3
"""The MNQ shadow ledger schema: validate, migrate the legacy no-trade rows, self-test.

One file per arm, one row per trading session, eight columns:

    session,arm,side,retro_entry_utc,retro_exit_utc,retro_net,execution,reason

  session          YYYY-MM-DD trade date, strictly increasing, one row per session
  arm              monday|orb|combined|control (must match the directory)
  side             long|short for a trade, no_trade for a session the arm did not trade
  retro_entry_utc  ISO UTC instant (empty on a no_trade row)
  retro_exit_utc   ISO UTC instant (empty on a no_trade row)
  retro_net        signed dollars for the retrospective reference (empty on a no_trade row;
                   empty means "not applicable", never zero)
  execution        always "unknown" for the shadow: a delayed bar cannot price a fill
  reason           free text, non-empty, no comma/CR (the writer never quotes fields)

A no_trade row used to be written with one comma too few (`...,no_trade,,,unknown,...`),
which gave it 7 fields and shifted every column a CSV reader reads by name. `migrate`
inserts the missing empty retro_net field and changes nothing else; it is idempotent.

Usage:
    shadow_ledger.py validate ROOT [--no-state]   # ROOT is research/mnq-shadow-...
    shadow_ledger.py migrate  ROOT [--write]      # default is a dry run
    shadow_ledger.py selftest
"""
import argparse
import csv
import datetime as dt
import io
import json
import math
import os
import sys

HEADER = ["session", "arm", "side", "retro_entry_utc", "retro_exit_utc", "retro_net",
          "execution", "reason"]
ARMS = ["monday", "orb", "combined", "control"]
START_BALANCE = 50000.0


def fail(msg):
    raise ValueError(msg)


def parse_iso(text, what):
    try:
        return dt.datetime.strptime(text, "%Y-%m-%dT%H:%M:%SZ")
    except ValueError:
        fail(f"{what} is not an ISO UTC instant: {text!r}")


def validate_text(text, arm=None):
    """Return (rows, problems). rows are dicts in the schema; problems non-empty means invalid."""
    problems = []
    if "\r" in text:
        problems.append("file contains CR bytes; the ledger is LF-only")
        text = text.replace("\r", "")
    if not text.endswith("\n"):
        problems.append("file does not end with a newline")
    lines = text.split("\n")
    if lines and lines[-1] == "":
        lines.pop()
    if not lines or lines[0] != ",".join(HEADER):
        problems.append("header is not: " + ",".join(HEADER))
        return [], problems
    rows = []
    seen = {}
    last_session = ""
    for lineno, line in enumerate(lines[1:], 2):
        if line == "":
            problems.append(f"line {lineno}: blank line")
            continue
        fields = next(csv.reader([line]))
        if len(fields) != 8:
            problems.append(f"line {lineno}: {len(fields)} fields, expected 8")
            continue
        r = dict(zip(HEADER, fields))
        where = f"line {lineno} ({r['session']})"
        try:
            dt.datetime.strptime(r["session"], "%Y-%m-%d")
        except ValueError:
            problems.append(f"{where}: session is not YYYY-MM-DD")
            continue
        if r["session"] <= last_session:
            problems.append(f"{where}: sessions must be unique and increasing")
        last_session = r["session"]
        if arm is not None and r["arm"] != arm:
            problems.append(f"{where}: arm {r['arm']!r} does not match {arm!r}")
        if r["session"] in seen:
            problems.append(f"{where}: duplicate session")
        seen[r["session"]] = True
        if r["execution"] != "unknown":
            problems.append(f"{where}: execution must be 'unknown' in the shadow")
        if not r["reason"]:
            problems.append(f"{where}: empty reason")
        if r["side"] == "no_trade":
            for k in ("retro_entry_utc", "retro_exit_utc", "retro_net"):
                if r[k] != "":
                    problems.append(f"{where}: no_trade row must leave {k} empty")
            if r["retro_net"] == "":
                pass
        elif r["side"] in ("long", "short"):
            for k in ("retro_entry_utc", "retro_exit_utc"):
                if not r[k]:
                    problems.append(f"{where}: trade row needs {k}")
                else:
                    try:
                        parse_iso(r[k], k)
                    except ValueError as e:
                        problems.append(f"{where}: {e}")
            try:
                v = float(r["retro_net"])
                if not math.isfinite(v):
                    raise ValueError
            except ValueError:
                problems.append(f"{where}: retro_net is not a finite number: {r['retro_net']!r}")
        else:
            problems.append(f"{where}: unknown side {r['side']!r}")
        rows.append(r)
    return rows, problems


def check_balance(rows, state_path, notes):
    if not os.path.exists(state_path):
        return
    st = json.load(open(state_path))
    total = sum(float(r["retro_net"]) for r in rows
                if r["side"] in ("long", "short") and r["retro_net"] != "")
    expected = START_BALANCE + total
    actual = float(st.get("balance", float("nan")))
    if abs(expected - actual) > 0.005:
        notes.append(f"balance {actual:.2f} != {START_BALANCE:.0f} + ledger sum {total:.2f} "
                     f"= {expected:.2f}")
    done = st.get("sessions_already_done")
    if done is not None and len(rows) != done:
        notes.append(f"ledger rows {len(rows)} != sessions_already_done {done}")


def validate_root(root, check_state=True):
    problems, notes = [], []
    arms = [a for a in ARMS if os.path.exists(os.path.join(root, "run", a, "ledger.csv"))]
    if not arms:
        problems.append(f"no arm ledgers under {root}/run")
    for arm in arms:
        path = os.path.join(root, "run", arm, "ledger.csv")
        try:
            text = open(path, encoding="utf-8").read()
        except OSError as e:
            problems.append(f"{arm}: {e}")
            continue
        rows, probs = validate_text(text, arm)
        problems += [f"{arm}: {p}" for p in probs]
        if check_state and not probs:
            check_balance(rows, os.path.join(root, "run", arm, "state.json"), notes)
    return problems, notes


def migrate_text(text):
    """Insert the missing empty retro_net in legacy 7-field no-trade rows. Returns (text, n)."""
    if "\r" in text:
        fail("refusing to migrate a file with CR bytes; inspect it first")
    lines = text.split("\n")
    out, changed = [], 0
    for line in lines:
        if line == "" or line.startswith("session,arm,"):
            out.append(line)
            continue
        fields = next(csv.reader([line]))
        if len(fields) == 8:
            out.append(line)
            continue
        legacy = (len(fields) == 7 and fields[2] == "no_trade" and fields[3] == ""
                  and fields[4] == "" and fields[5] == "unknown" and fields[6] != "")
        if not legacy:
            fail(f"cannot migrate a non-legacy row ({len(fields)} fields): {line!r}")
        fields.insert(5, "")
        out.append(",".join(fields))
        changed += 1
    return "\n".join(out), changed


def migrate_root(root, write):
    for arm in ARMS:
        path = os.path.join(root, "run", arm, "ledger.csv")
        if not os.path.exists(path):
            continue
        text = open(path, encoding="utf-8").read()
        new, n = migrate_text(text)
        before, bp = validate_text(text, arm)
        after, ap = validate_text(new, arm)
        if ap:
            fail(f"{arm}: migrated text does not validate: {ap[0]}")
        data_lines = [l for l in text.split("\n")[1:] if l]
        if len(after) != len(data_lines):
            fail(f"{arm}: migration changed the row count ({len(data_lines)} -> {len(after)})")
        print(f"{arm}: {n} row(s) rewritten, {len(after)} rows total, "
              f"problems before={len(bp)} after={len(ap)}")
        if write and n:
            tmp = path + ".tmp"
            with open(tmp, "w", encoding="utf-8", newline="") as f:
                f.write(new)
            os.replace(tmp, path)


def selftest():
    checks = 0

    def check(cond, what):
        nonlocal checks
        checks += 1
        if not cond:
            raise AssertionError(what)

    good = (",".join(HEADER) + "\n"
            "2026-12-21,orb,no_trade,,,,unknown,no breakout before the deadline\n"
            "2026-12-22,orb,short,2026-12-22T16:46:00Z,2026-12-22T21:09:00Z,-357.24,unknown,"
            "reference computed from the level assumption\n")
    rows, probs = validate_text(good, "orb")
    check(probs == [], f"valid file: {probs}")
    check(len(rows) == 2, "two rows")
    check(rows[0]["side"] == "no_trade" and rows[0]["retro_net"] == "", "no-trade row parses")
    check(rows[1]["side"] == "short" and abs(float(rows[1]["retro_net"]) + 357.24) < 1e-9,
          "trade row parses")
    # A consumer that sums only trade rows reads both kinds.
    total = sum(float(r["retro_net"]) for r in rows if r["side"] in ("long", "short"))
    check(abs(total + 357.24) < 1e-9, "consumer sum ignores the empty no-trade net")

    legacy = (",".join(HEADER) + "\n"
              "2026-12-21,orb,no_trade,,,unknown,no breakout before the deadline\n")
    _, p2 = validate_text(legacy, "orb")
    check(p2 and "7 fields" in p2[0], "the legacy row is rejected by validate")
    fixed, n = migrate_text(legacy)
    check(n == 1, "migrate rewrites one row")
    _, p3 = validate_text(fixed, "orb")
    check(p3 == [], f"migrated file validates: {p3}")
    check(fixed == good.split("\n2026-12-22")[0] + "\n", "migration changes only that row")
    again, n2 = migrate_text(fixed)
    check(n2 == 0 and again == fixed, "migrate is idempotent")
    try:
        migrate_text(",".join(HEADER) + "\n2026-12-21,orb,long,2026-12-21T15:30:00Z\n")
        check(False, "a malformed trade row must be refused")
    except ValueError:
        check(True, "a malformed trade row is refused")

    # Balance reconciliation example with a temp state file.
    import tempfile
    with tempfile.TemporaryDirectory() as d:
        open(os.path.join(d, "state.json"), "w").write(json.dumps(
            {"balance": START_BALANCE - 357.24, "sessions_already_done": 2}))
        notes = []
        check_balance(rows, os.path.join(d, "state.json"), notes)
        check(notes == [], f"balance reconciles: {notes}")
        rows_bad = [dict(rows[1], retro_net="-1.00"), rows[0]]
        notes = []
        check_balance(rows_bad, os.path.join(d, "state.json"), notes)
        check(any("balance" in n for n in notes), "a wrong balance is reported")
    print(f"shadow ledger schema selftest passed ({checks} checks)")


def main():
    ap = argparse.ArgumentParser(description="Validate or migrate the MNQ shadow ledger schema")
    sub = ap.add_subparsers(dest="cmd", required=True)
    v = sub.add_parser("validate")
    v.add_argument("root")
    v.add_argument("--no-state", action="store_true")
    m = sub.add_parser("migrate")
    m.add_argument("root")
    m.add_argument("--write", action="store_true", help="apply (default is a dry run)")
    sub.add_parser("selftest")
    args = ap.parse_args()
    if args.cmd == "selftest":
        selftest()
    elif args.cmd == "migrate":
        migrate_root(args.root, args.write)
    else:
        problems, notes = validate_root(args.root, not args.no_state)
        for n in notes:
            print("NOTE:", n)
        for p in problems:
            print("PROBLEM:", p)
        if problems or notes:
            return 1
        print(f"ledgers valid under {args.root}/run; balances reconcile with state.json")
    return 0


if __name__ == "__main__":
    sys.exit(main())
