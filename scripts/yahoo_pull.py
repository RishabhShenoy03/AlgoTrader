#!/usr/bin/env python3
"""Pull intraday OHLCV bars for a Yahoo Finance symbol via the public chart endpoint.

Research-only data of limited provenance: Yahoo's futures symbols (GC=F, MGC=F) are a
vendor front-month stitch with an undocumented roll, timestamps are bar *start* in UTC,
volume has been unreliable since late 2025, and personal-use terms apply. Every pull
writes the raw JSON, a CSV in the project's bar format, and a manifest with SHA-256
hashes so a run can be tied to exactly what was downloaded.
"""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import sys
import urllib.request
from pathlib import Path

UA = "Mozilla/5.0 (research pull; standard library urllib)"


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def fetch(symbol: str, interval: str, range_: str) -> dict:
    # `range` may be a Yahoo keyword (60d, 730d, max) or an explicit epoch span "P1:P2";
    # long daily spans must use explicit periods or Yahoo silently coarsens the granularity.
    if ":" in range_:
        p1, p2 = range_.split(":", 1)
        span = f"period1={p1}&period2={p2}"
    else:
        span = f"range={range_}"
    url = (f"https://query1.finance.yahoo.com/v8/finance/chart/{urllib.request.quote(symbol)}"
           f"?interval={interval}&{span}&includePrePost=true&events=div%2Csplits")
    req = urllib.request.Request(url, headers={"User-Agent": UA})
    with urllib.request.urlopen(req, timeout=60) as resp:
        return json.load(resp)


def to_rows(payload: dict, ticker: int) -> list[list]:
    result = payload["chart"]["result"][0]
    stamps = result.get("timestamp", [])
    q = result["indicators"]["quote"][0]
    rows = []
    for i, ts in enumerate(stamps):
        o, h, l, c = q["open"][i], q["high"][i], q["low"][i], q["close"][i]
        if None in (o, h, l, c):
            continue
        v = q.get("volume", [None] * len(stamps))[i]
        when = dt.datetime.fromtimestamp(ts, dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        rows.append([when, ticker, f"{o:.4f}", f"{h:.4f}", f"{l:.4f}", f"{c:.4f}", v if v is not None else 0])
    return rows


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--symbol", required=True)
    ap.add_argument("--interval", required=True, help="e.g. 1h, 15m")
    ap.add_argument("--range", dest="range_", required=True, help="e.g. 730d, 60d")
    ap.add_argument("--ticker", type=int, default=1)
    ap.add_argument("--out-dir", required=True)
    args = ap.parse_args()

    out = Path(args.out_dir)
    out.mkdir(parents=True, exist_ok=True)
    stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    base = f"{args.symbol.replace('=', '')}_{args.interval}_{args.range_}_{stamp}"
    payload = fetch(args.symbol, args.interval, args.range_)
    raw = out / f"{base}.json"
    raw.write_text(json.dumps(payload))
    rows = to_rows(payload, args.ticker)
    csv_path = out / f"{base}.csv"
    with csv_path.open("w") as fh:
        fh.write("date,ticker,open,high,low,close,volume\n")
        for r in rows:
            fh.write(",".join(str(x) for x in r) + "\n")
    events = payload["chart"]["result"][0].get("events", {})
    if events.get("dividends"):
        div_path = out / f"{base}.dividends.csv"
        with div_path.open("w") as fh:
            fh.write("ex_date,amount\n")
            for ev in sorted(events["dividends"].values(), key=lambda e: e["date"]):
                fh.write(f"{dt.datetime.fromtimestamp(ev['date'], dt.timezone.utc).date().isoformat()},{ev['amount']}\n")
    if events.get("splits"):
        (out / f"{base}.splits.json").write_text(json.dumps(events["splits"], indent=2))
    meta = payload["chart"]["result"][0]["meta"]
    manifest = {
        "symbol": args.symbol, "interval": args.interval, "range": args.range_,
        "retrieved_utc": stamp, "rows": len(rows),
        "first": rows[0][0] if rows else None, "last": rows[-1][0] if rows else None,
        "exchange_tz": meta.get("exchangeTimezoneName"), "data_granularity": meta.get("dataGranularity"),
        "raw_sha256": sha256(raw), "csv_sha256": sha256(csv_path),
        "source": "Yahoo Finance v8 chart endpoint; vendor front-month stitch; personal research use",
    }
    (out / f"{base}.manifest.json").write_text(json.dumps(manifest, indent=2))
    print(json.dumps(manifest, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
