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

## 2. Time semantics — the important caveat

IBKR does not attach an exchange timestamp to delayed top-of-book ticks, and the delay is
not contractually 15 minutes. Each CSV row therefore records:

| Column | Meaning |
| --- | --- |
| `receipt_utc` | when the sampler finished reading the quote |
| `market_time_estimate_utc` | `receipt_utc − assumed_delay_s` (default 900 s) — a **nominal** estimate |
| `market_time_uncertainty_s` | width of the window the true quote time may lie in |

Read every observation as *"the spread at some unknown instant inside
[receipt − uncertainty, receipt]"*. It is not a timestamped market event, and it must not
be joined to a specific historical bar.

## 3. Observation schedule

Anchors are the CRT entry instants, which are fixed offsets from each declared session
start (480, 720 and 960 minutes → **02:00, 06:00 and 10:00 ET**), so the plan follows
daylight saving automatically: the schedule encodes the offset in force.

- pre-entry sweep: T−5 min … T at 60 s
- entry sweep: T … T+5 min at 60 s
- exit checkpoints: T+1 h, +2 h, +3 h, +4 h (the maximum hold)
- When an instant is both an entry anchor and an earlier candle's +4 h checkpoint
  (02:00 + 4 h = 06:00), the row is labelled `entry`.

Per session: 3 anchors × 11 = 33 samples + 12 exit checkpoints ≈ 40 rows
(≈ 45 with rounding), about 1.2 k rows/month, a few hundred kB.

## 4. Record format

Append-only CSV, one row per attempt:

`key, receipt_utc, planned_utc, session_id, symbol, contract_id, market_data_type, bid, ask,
last, mid, spread, spread_ticks, spread_bps, quality, note, market_time_estimate_utc,
market_time_uncertainty_s, attempt`

Quality flags (only `ok` rows enter spread statistics; the rest are retained for
diagnosis):

| Flag | Meaning |
| --- | --- |
| `ok` | two-sided, positive, uncrossed, not stale |
| `crossed` | bid > ask |
| `zero` | non-positive price |
| `missing` | bid or ask absent |
| `stale` | type is `delayed-frozen`/`frozen`, or the same quote repeated for `--stale-repeats` samples |
| `error` | the client failed (retained with the IBKR message) |

`key` is the planned instant (or the receipt second for `--once`), and the writer refuses
to append a key that already exists — so a restart or a repeated timer run cannot
duplicate an observation.

## 5. Running it

```sh
# 1. plan the instants for a date range (local ET dates)
python3 scripts/gc_quote_sampler.py plan \
  --schedule results/crt-gold-overnight/schedule/gc-2026q4-utc-sessions.csv \
  --from 2026-11-30 --to 2026-12-04 --out results/gc-quote-observations/plan.csv

# 2. sample the plan (foreground; in a terminal or under nohup by the operator)
export LD_LIBRARY_PATH=/home/rish/.local/share/algotrader/build-deps/usr/lib/aarch64-linux-gnu
python3 scripts/gc_quote_sampler.py sample \
  --binary ./build/ibkr/algotrader \
  --instruments results/crt-gold/gc-2026-12.inst.csv \
  --account <paper-id> --client-id 91 \
  --plan results/gc-quote-observations/plan.csv \
  --out results/gc-quote-observations/gc-quotes.csv

# 3. a single manual reading, for smoke tests
python3 scripts/gc_quote_sampler.py sample ... --once --session-label manual
```

Client id **91** is deliberate: the daily-signal and history paths use 17, so the sampler
cannot collide with them. Each sample opens and closes its own gateway connection, which
is what lets it survive a gateway restart without special handling; a transient farm error
(2103/2119) is retried with backoff, and a missing entitlement (354) aborts immediately
because retrying cannot help.

Exit codes: `0` ok, `3` entitlement missing, `4` every attempt in the window failed.

## 6. Limitations

- Delayed, ~15 minutes (unverified exact lag), **indicative not tradable**.
- Top-of-book snapshot only: no depth, no size, no last-trade context, no exchange
  timestamp.
- One observation per minute cannot capture a spike between samples; the minimum spread
  seen is a lower bound, the maximum is a sampled maximum.
- Frozen/stale feeds are detected only heuristically (frozen type flag, or an unchanging
  quote across consecutive samples).
- Nothing here measures fill probability: a quote at the target price does not mean a
  resting limit fills there.

## 7. How this feeds the cost question

The audited break-even is **3.97 bps all-in per side** (3.359 bps slippage + 0.61 bps
fees). Measured spreads will be used to replace the assumed 2 bps, as a *cost input*:

    measured_spread_bps / 2  +  commission_bps  ->  plausibility band vs 3.97 bps

This is a re-pricing of the **assumption**, applied to the same historical trade list. It
is explicitly **not** a re-execution: quotes collected in December 2026 are not the market
that existed at the trades in September–November 2026, and joining them to those bars
would manufacture evidence that does not exist.

## 8. Why spreads alone cannot establish target-fill probability

The strategy credits a fill at the target whenever the target is *touched*. Whether a
resting limit fills depends on queue position, order size versus displayed size, whether
price trades *through* or merely *touches* the level, and the state of the book — none of
which a delayed BBO snapshot observes. Two-sided quotes also say nothing about the
probability that a marketable stop exits near its trigger during a fast move. Measuring
fills requires either live depth data or actual (paper) order outcomes, both outside this
pipeline's scope.
