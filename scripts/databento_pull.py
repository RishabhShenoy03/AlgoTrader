#!/usr/bin/env python3
"""Quote, and only then pull, CME Globex history from Databento (GLBX.MDP3).

Two commands:

  quote   call metadata.get_cost for each (schema, symbols) request and print the USD figure.
          Spends nothing.
  pull    download the same requests. Refuses to start if the quoted total exceeds --max-usd
          (default 0, which means "only proceed if Databento quotes it as covered by credit /
          zero"), writes DBN + CSV + a manifest with SHA-256 hashes and the exact request.

The API key is read from $DATABENTO_API_KEY or from a `KEY=VALUE` file passed with --key-file
(for example ~/.config/algotrader/databento.env, mode 600). It is never printed or written.

Parent symbology (`GC.FUT`) returns every listed expiry; `definition` gives the listing and
expiry of each so rolls can be built from real contract months. OHLCV `ts_event` is the bar OPEN.
"""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
import sys
from pathlib import Path

DATASET = "GLBX.MDP3"
DEFAULT_START = "2010-06-06"  # GLBX.MDP3 history begins here


def load_key(path: str | None) -> str:
    if path:
        for line in Path(path).read_text().splitlines():
            if line.startswith("DATABENTO_API_KEY="):
                return line.split("=", 1)[1].strip().strip('"')
    key = os.environ.get("DATABENTO_API_KEY", "")
    if not key:
        sys.exit("no API key: set DATABENTO_API_KEY or pass --key-file")
    return key


def sha256(p: Path) -> str:
    h = hashlib.sha256()
    with p.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def requests_for(symbols: list[str], start: str, end: str, schemas: list[str]):
    return [{"dataset": DATASET, "schema": s, "symbols": symbols, "stype_in": "parent",
             "start": start, "end": end} for s in schemas]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("command", choices=("quote", "pull", "download"))
    ap.add_argument("--batch-schemas", default="ohlcv-1m,definition",
                    help="schemas submitted as batch jobs (billed once, re-downloadable for 30 days)")
    ap.add_argument("--symbols", default="GC.FUT,MGC.FUT,MCL.FUT")
    ap.add_argument("--schemas", default="definition,ohlcv-1d,ohlcv-1m")
    ap.add_argument("--start", default=DEFAULT_START)
    ap.add_argument("--end", default=dt.date.today().isoformat())
    ap.add_argument("--key-file")
    ap.add_argument("--max-usd", type=float, default=0.0, help="refuse to pull above this quoted total")
    ap.add_argument("--out-dir", default="results/databento")
    args = ap.parse_args()

    if args.command == "download":
        return download(args)

    import databento as db  # imported late so `quote` gives a clear error if the client is missing

    client = db.Historical(load_key(args.key_file))
    symbols = [s.strip() for s in args.symbols.split(",") if s.strip()]
    schemas = [s.strip() for s in args.schemas.split(",") if s.strip()]
    reqs = requests_for(symbols, args.start, args.end, schemas)

    quotes, total = [], 0.0
    for r in reqs:
        cost = client.metadata.get_cost(**r)
        size = client.metadata.get_billable_size(**r)
        quotes.append({**r, "usd": round(float(cost), 4), "billable_bytes": int(size)})
        total += float(cost)
        print(f"{r['schema']:<11} {','.join(symbols):<24} {args.start}..{args.end}  "
              f"{int(size)/1e6:9.1f} MB  USD {float(cost):8.2f}")
    print(f"TOTAL quoted: USD {total:.2f}  (credit on the account is applied at billing; the quote does not net it)")

    if args.command == "quote":
        return 0
    if total > args.max_usd:
        sys.exit(f"refusing to pull: quoted USD {total:.2f} exceeds --max-usd {args.max_usd:.2f}")

    out = Path(args.out_dir) / dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out.mkdir(parents=True, exist_ok=False)
    manifest = {"dataset": DATASET, "requests": quotes, "total_usd_quoted": round(total, 4),
                "retrieved_utc": out.name, "files": [], "batch_jobs": []}
    # Batch jobs are billed once and stay re-downloadable from any device for 30 days, which
    # matters for anything large; streaming (get_range) is billed on every request.
    for r in reqs:
        base_name = f"{r['schema']}_{'_'.join(s.split('.')[0] for s in symbols)}_{args.start}_{args.end}"
        if r["schema"] in args.batch_schemas.split(","):
            job = client.batch.submit_job(**r, encoding="dbn", compression="zstd", split_duration="none")
            manifest["batch_jobs"].append({"schema": r["schema"], "job_id": job["id"], "state": job["state"],
                                           "cost_usd": job.get("cost_usd"), "name": base_name})
            print(f"batch job submitted: {r['schema']} id={job['id']} state={job['state']} cost={job.get('cost_usd')}")
            continue
        dbn = (out / base_name).with_suffix(".dbn.zst")
        store = client.timeseries.get_range(**r, path=str(dbn))
        df = store.to_df()
        csv_path = (out / base_name).with_suffix(".csv")
        df.to_csv(csv_path)
        manifest["files"].append({"schema": r["schema"], "dbn": dbn.name, "dbn_sha256": sha256(dbn),
                                  "csv": csv_path.name, "csv_sha256": sha256(csv_path), "rows": int(len(df))})
        print(f"wrote {dbn.name} ({len(df)} rows)")
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2))
    print(f"manifest: {out / 'manifest.json'}")
    if manifest["batch_jobs"]:
        print("batch jobs run on Databento's side; fetch them with: databento_pull.py download --out-dir", out)
    return 0


def download(args) -> int:
    """Download finished batch jobs listed in a manifest into the same directory."""
    import databento as db

    client = db.Historical(load_key(args.key_file))
    out = Path(args.out_dir)
    mpath = out / "manifest.json"
    manifest = json.loads(mpath.read_text())
    states = {j["id"]: j for j in client.batch.list_jobs()}
    pending = 0
    for job in manifest["batch_jobs"]:
        live = states.get(job["job_id"], {})
        job["state"] = live.get("state", job.get("state"))
        job["cost_usd"] = live.get("cost_usd", job.get("cost_usd"))
        if job["state"] != "done":
            pending += 1
            print(f"{job['schema']}: {job['state']}")
            continue
        if job.get("downloaded"):
            continue
        files = client.batch.download(job_id=job["job_id"], output_dir=str(out / job["job_id"]))
        job["downloaded"] = [{"file": str(Path(f).relative_to(out)), "sha256": sha256(Path(f)), "bytes": Path(f).stat().st_size}
                             for f in files]
        print(f"{job['schema']}: downloaded {len(files)} file(s) to {out / job['job_id']}")
    mpath.write_text(json.dumps(manifest, indent=2))
    return 2 if pending else 0


if __name__ == "__main__":
    sys.exit(main())
