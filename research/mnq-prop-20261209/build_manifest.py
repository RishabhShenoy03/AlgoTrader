#!/usr/bin/env python3
"""Write manifest.json: what was requested, from which contract, and the hash of every
artifact that supports the claim. Re-runnable; it never touches the broker."""
import csv
import datetime as dt
import hashlib
import json
import os
import platform
import subprocess

ROOT = os.path.dirname(os.path.abspath(__file__))


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def csv_rows(path):
    with open(path, newline="") as f:
        out = []
        for row in csv.DictReader(f, restkey="extra"):
            out.append({str(k): ("" if v is None else (v if isinstance(v, str) else str(v)))
                        for k, v in row.items()})
        return out


def describe(path):
    entry = {
        "path": os.path.relpath(path, ROOT),
        "bytes": os.path.getsize(path),
        "sha256": sha256(path),
    }
    if path.endswith(".csv"):
        with open(path, newline="") as f:
            rows = list(csv.reader(f))
        if rows and rows[0] and rows[0][0] == "date" and len(rows) > 1:
            entry["bars"] = len(rows) - 1
            entry["first_utc"] = rows[1][0]
            entry["last_utc"] = rows[-1][0]
    return entry


def main():
    files = []
    for rel in ("bars/mnq-2026-12-1min-raw.csv", "bars/mnq-2026-12-5min-raw.csv",
                "verification.json", "verification.md", "contracts.csv", "requests.csv",
                "verify_mnq.py", "prepare_prop_input.py", "README.md",
                "PREDECLARATION.md", "RESULTS.md", "AUDIT.md", "ONE_MINUTE.md", "comparison.md",
                "AUDIT-303d2fb.md", "FROZEN.md",
                "bars/mnq-stitched-jun-sep-1min-liq.csv", "bars/mnq-stitched-jun-sep-5min-liq.csv",
                "stitch-jun-sep-manifest-liq.json",
                "build_stitch_1min.py", "compare_resolutions.py", "stitch-jun-sep-manifest.json",
                "bars/mnq-stitched-jun-sep-1min.csv", "bars/mnq-stitched-jun-sep-5min.csv",
                "schedule/stitched-jun-sep-sessions.csv",
                "build_stitch.py", "stitch-manifest.json",
                "bars/mnq-stitched-jun-oct-5min.csv",
                "schedule/stitched-jun-oct-sessions.csv",
                "bars/mnq-front-1min-cst.csv",
                "schedule/cme-equity-index-sessions.csv",
                "probe-5min-front-6m/bars.csv"):
        p = os.path.join(ROOT, rel)
        if os.path.exists(p):
            files.append(describe(p))

    # Probe files are reproducible and gitignored; hash the ones on disk anyway so a
    # later audit can tell whether the local evidence still matches the report.
    probes = []
    for name in sorted(os.listdir(ROOT)):
        p = os.path.join(ROOT, name, "bars.csv")
        if os.path.isdir(os.path.join(ROOT, name)) and name.startswith("probe-") and os.path.exists(p):
            probes.append(describe(p))

    manifest = {
        "generated_utc": dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "purpose": "MNQ historical sample for a prop-firm rule replay; read-only, no orders",
        "environment": {
            "host": platform.node(),
            "kernel": platform.release(),
            "gateway": "IB Gateway paper, 127.0.0.1:4002",
            "account": "DUR3****2",
            "client_ids": [77, 78, 91],
            "note": "client 91 is the GC quote sampler, untouched by this work",
        },
        "contracts_source": "IBKR reqContractDetails via `algotrader ibkr-contract --exchange CME`",
        "contracts": csv_rows(os.path.join(ROOT, "contracts.csv")),
        "requests": csv_rows(os.path.join(ROOT, "requests.csv")),
        "files": files,
        "probes_on_disk": probes,
        "arms": sorted(os.path.relpath(os.path.join(dp, f), ROOT)
                       for root in ("arms", "arms-jun-oct", "arms-policy", "arms-jun-oct-policy",
                     "arms-jun-sep-1min", "arms-jun-sep-5min", "arms-jun-sep-policy",
                     "arms-jun-oct-preserved", "arms-novdec-rerun", "arms-jun-sep-liq-1min",
                     "arms-jun-sep-liq-5min", "arms-jun-sep-1min-prefix", "arms-jun-sep-5min-prefix")
                       for dp, _, fs in os.walk(os.path.join(ROOT, root))
                       for f in fs if f.endswith(".csv")),
        "exchange_schedule": {
            "session": "CME Globex equity index: Sun 17:00 - Fri 16:00 CT, 60 minute break at 16:00 CT",
            "timezone": "America/Chicago (DST handled by the tz database, not by hand)",
            "thanksgiving_2026": "Thu 2026-11-26 halt 12:00 CT, reopen 17:00 CT; Fri 2026-11-27 close 12:15 CT",
            "sources": [
                "https://www.cmegroup.com/trading-hours (retrieved 2026-12-09)",
                "https://support.ninjatrader.com/s/article/2026-Holiday-Trading-Hours (retrieved 2026-12-09)",
                "https://lpfutures.com/thanksgiving-2026-futures-trading-hours/ (retrieved 2026-12-09)",
            ],
            "independent_check": "sessions in verification.md were built from these rules, never from the bars",
        },
        "broker_notes": {
            "warning_2188": "IBKR 2188 'Up-to-the-second historical data requires additional subscription' "
                            "appears on every request and does not block 1-minute or 5-minute bars",
            "market_data_type": "delayed entitlement (type 1 returns error 354 on this login); "
                                "historical bars are served regardless",
            "pacing": "6 requests / 2 s and 60 / 10 min per contract; identical requests inside 15 s are refused. "
                      "11 historical requests were made here, spaced by seconds, with no refusals",
        },
        "assumptions": {
            "initial_margin_usd": 2600,
            "initial_margin_note": "local simulator input, not a broker figure; no order was risk-checked against it",
            "commission_per_side": 0.37,
            "exchange_fee_per_side": 0.25,
            "cost_note": "costs are assumptions for the prop_sim run, not an IBKR commission schedule",
        },
        "limitations": [
            "Every series is a single contract. There is no continuous front-month series and no roll handling.",
            "The Dec-2026 contract expires 2026-12-18; data after that needs the Mar-2027 series, so any "
            "replay crossing the roll must stitch two contracts and record the seam.",
            "1-minute history is complete for the returned 30-trading-day window but only partially "
            "available further back (see requests.csv ids 6 and 7).",
            "5-minute history beyond ~3 months was not retrievable in one request (client timeout, id 8).",
            "Bars are TRADES bars: a minute with no trade has no bar. In the liquid front month this did not "
            "occur (0 missing minutes), but it does occur in deferred months (27% zero-volume bars).",
        ],
    }
    with open(os.path.join(ROOT, "manifest.json"), "w") as f:
        json.dump(manifest, f, indent=2, sort_keys=True)
    print(json.dumps({"files": len(files), "probes": len(probes),
                      "first": files[0]["path"] if files else None,
                      "bars_1min": next((x.get("bars") for x in files
                                         if "1min-raw" in x["path"]), None)}, indent=2))


if __name__ == "__main__":
    main()
