# GC bid/ask observation pipeline (read-only, delayed data)

Purpose: measure what the account can actually see about GC execution conditions, so the
CRT cost assumption (2 bps per side) can be replaced with an observation instead of a
guess. This pipeline **never** submits, modifies or cancels an order, and it never feeds
the strategy.

## 1. What the entitlement actually provides

Measured on this account, 2026-11-29, against IB Gateway on port 4002:

| Request | Result |
| --- | --- |
| `ibkr-quotes --market-data-type 1` (live) | `IBKR error 354: Requested market data is not subscribed … Delayed market data is available.` |
| `ibkr-quotes --market-data-type 3` (delayed) | `Watchlist quote: GC type=delayed`, `bid=3685.8`, `ask=3686.7` |

So the account has **no live futures top-of-book**, and delayed top-of-book does work.
There is no market-depth (`reqMktDepth`) or tick-by-tick (`reqTickByTickData`) support in
the code at all, and no bid/ask historical bars (`reqHistoricalData` is hard-wired to
`TRADES`). Anything beyond delayed BBO needs a subscription plus new client code.

## 2. Time semantics — delayed data is not stamped

IBKR does not attach an exchange timestamp to delayed top-of-book ticks, and the delay is
not contractually 15 minutes. Four distinct times matter, and all are kept:

| Field | Meaning |
| --- | --- |
| `intended_market_utc` | the instant we want to characterise — e.g. the 02:00 ET entry |
| `planned_utc` (`sample_at_utc` in the plan) | `intended + delay_offset` (default 900 s) — when the quote is requested |
| `receipt_utc` | when the sampler finished reading it |
| `market_time_estimate_utc` | `receipt − delay_offset`, a **nominal** estimate only |
| `market_time_uncertainty_s` | width of the window the true quote time may fall in (default 900 s) |
| `applied_delay_offset_s` | the offset actually used, so older rows stay interpretable |

Reading rule: an observation belongs to **some unknown instant inside
[receipt − uncertainty, receipt]**, intended to bracket `intended_market_utc`. It is not an
exchange-timestamped event. Never join a row to a specific historical bar, and never present
`receipt_utc` as the market time.

Because the sample is taken 15 minutes after the instant of interest, a row aimed at the
02:00 ET entry is requested at 02:15 ET and represents roughly 02:00 ET — *assuming* the
publication delay really is about 15 minutes. That assumption is recorded per row and is
not verified, which is why the sweep is described as a window and not a point. Observed
spread of this design, 2026-11-30 01:13Z: intended 00:58Z → receipt 01:13Z, offset 900 s.

## 3. Observation schedule

Anchors are the CRT entry instants, fixed offsets from each declared session start
(480, 720 and 960 minutes → **02:00, 06:00 and 10:00 ET**), so the plan follows daylight
saving automatically: the schedule already encodes the offset in force.

- pre-entry sweep: intended T−5 min … T−1 min at 60 s
- entry sweep: intended T … T+5 min at 60 s
- exit checkpoints: T+1 h, +2 h, +3 h, +4 h (the maximum hold)
- Collisions resolve by priority (`entry` > `pre-entry` > `exit-window`), so an instant that
  is both 02:00's entry and an earlier candle's +4 h checkpoint is kept once.

Deployed period: **2026-11-29 → 2026-12-12** local — 10 sessions (Sun–Thu opens; Friday and
Saturday have no evening session and are excluded by construction). No CME holiday falls
inside: Thanksgiving is 26–28 November, Christmas 24–26 December, both outside the window.

Plan: **430 instants** — 180 entry, 150 pre-entry, 100 exit-window. Last sample
2026-12-11 19:15 UTC (14:00 ET).

Instrument: **GC February 2027, con_id 765079322**. The backtest used December 2026, which
reached first notice day on 2026-11-30; the deliverable month's book migrates to February,
so that is where executable spreads live during the observation period. This is a deliberate
deviation: the measured spread is for a *different contract month* than the audited sample —
an execution-environment measurement, not a re-run.

## 4. Record format

Append-only CSV, one row per attempt:

`key, intended_market_utc, planned_utc, receipt_utc, session_id, symbol, contract_id,
market_data_type, bid, ask, last, mid, spread, spread_ticks, spread_bps, quality, note,
market_time_estimate_utc, market_time_uncertainty_s, applied_delay_offset_s, attempt`

| Quality | Meaning |
| --- | --- |
| `ok` | two-sided, positive, uncrossed, not stale — the only rows that enter statistics |
| `crossed` | bid > ask |
| `zero` | non-positive price |
| `missing` | bid or ask absent |
| `stale` | `delayed-frozen`/`frozen` type, or the same quote repeated across `--stale-repeats` samples |
| `error` | the client failed; the IBKR message is kept in `note` |

`key` is the planned instant (or the receipt second for `--once`), and the writer refuses a
key that already exists, so a restart, a repeated timer run or two overlapping processes
cannot duplicate an observation. Failed attempts are recorded as `error` rows — a gateway
outage shows up as missing data, never as a fake quiet market.

## 5. Running it

```sh
python3 scripts/gc_quote_sampler.py plan \
  --schedule results/gc-quote-observations/schedule-2026-11-29_2026-12-12.csv \
  --from 2026-11-29 --to 2026-12-12 --delay-offset 900 \
  --out results/gc-quote-observations/plan.csv

export LD_LIBRARY_PATH=/home/rish/.local/share/algotrader/build-deps/usr/lib/aarch64-linux-gnu
python3 scripts/gc_quote_sampler.py sample --binary ./build/ibkr/algotrader \
  --instruments results/gc-quote-observations/gc-2027-02.inst.csv \
  --account <paper-id> --client-id 91 --delay-offset 900 \
  --plan results/gc-quote-observations/plan.csv \
  --out results/gc-quote-observations/gc-quotes.csv
```

`--once` takes a single reading (smoke tests). Exit codes: `0` ok, `3` entitlement missing,
`4` every attempt failed.

Client id **91** is deliberate: the daily-signal and history paths use 17, so the sampler
cannot collide with them. Each sample opens and closes its own gateway connection, which is
what lets it survive a gateway restart without special handling; a transient farm error
(2103/2119) is retried with backoff, and a missing entitlement (354) aborts immediately
because retrying cannot help.

## 6. Deployed service

Installed as a **user** unit (linger is already enabled on this Pi), so it needs no root:

| Item | Value |
| --- | --- |
| Unit | `~/.config/systemd/user/algotrader-gc-quotes.service` |
| Template | `packaging/algotrader-gc-quotes.service` (placeholders, committed) |
| Credentials | `~/.config/algotrader/gc-quotes.env` (mode 600, `ALGO_ACCOUNT=…`, not committed) |
| Data | `results/gc-quote-observations/gc-quotes.csv` (append-only, git-ignored) |
| Lock | `flock --nonblock` on `~/.local/share/algotrader/gc-quotes.lock` — a second instance exits immediately |
| Restart | `on-failure`, 60 s delay, but **not** on exit 3 (a missing entitlement would just loop) |
| Limits | `CPUQuota=25%`, `MemoryMax=256M`, `Nice=10`, idle I/O |

```sh
systemctl --user status algotrader-gc-quotes.service     # state, PID, recent log
journalctl --user -u algotrader-gc-quotes.service -f    # live log
systemctl --user stop algotrader-gc-quotes.service      # stop
systemctl --user disable algotrader-gc-quotes.service   # stop starting at boot
```

Export / inspect:

```sh
cd ~/Desktop/projects/AlgoTrader
python3 - <<'PY'
import csv, statistics
rows = [r for r in csv.DictReader(open("results/gc-quote-observations/gc-quotes.csv")) if r["quality"] == "ok"]
bps = [float(r["spread_bps"]) for r in rows]
print(len(rows), "usable rows; median", statistics.median(bps), "bps")
PY
```

## 7. Limitations

- Delayed, ~15 minutes (unverified exact lag), **indicative not tradable**.
- Top-of-book snapshot only: no depth, no size, no last-trade context, no exchange timestamp.
- One observation per minute cannot capture a spike between samples: the minimum spread seen
  is a lower bound, the maximum a sampled maximum.
- Frozen/stale feeds are detected only heuristically (type flag, or an unchanging quote
  across consecutive samples).
- Four-hour exit checkpoints sample the spread at that moment; they do not replay the path.

## 8. How this feeds the cost question

The audited break-even is **3.97 bps all-in per side** (3.359 bps slippage + 0.61 bps fees).
Measured spreads will be used to replace the assumed 2 bps, as a *cost input*:

    measured_spread_bps / 2  +  commission_bps  ->  plausibility band vs 3.97 bps

This is a re-pricing of the **assumption**, applied to the same historical trade list. It is
explicitly **not** a re-execution: quotes collected in December 2026 are not the market that
existed at the trades in September–November 2026, and joining them to those bars would
manufacture evidence that does not exist.

## 9. Why spreads alone cannot establish target-fill probability

The strategy credits a fill at the target whenever the target is *touched*. Whether a resting
limit fills depends on queue position, order size versus displayed size, whether price trades
*through* or merely *touches* the level, and the state of the book — none of which a delayed
BBO snapshot observes. Two-sided quotes also say nothing about the probability that a
marketable stop exits near its trigger during a fast move. Measuring fills requires either
live depth data or actual (paper) order outcomes, both outside this pipeline's scope.
