# Edge search, experiment 3 (Databento 15-minute, 2010 to 2026), pre-registration

Date: 2026-12-01, written while the Databento batch jobs were still queued, before any 1-minute
bar had been seen. Scripts: `scripts/databento_to_bars.py` (bar construction), the project's own
`crt-clock` binary (CRT), `scripts/edge_search.py --resolution 15m` (clock arms).

## Data

- Databento `GLBX.MDP3`, `ohlcv-1m`, parent symbology `GC.FUT`, `MGC.FUT`, `MCL.FUT`,
  2010-06-06 to 2026-12-01, batch job `GLBX-20261201-UH96DLF8BK`; `definition` job
  `GLBX-20261201-8LRE9YNMAS`; `ohlcv-1d` streamed (manifest `results/databento/20261201T084152Z/`).
- Active contract per trade date from `research/edge-search/calendars/<ROOT>_daily_active.csv`
  (highest volume, 3-session hysteresis, forward only). Bars are taken from that contract only;
  no price adjustment is applied (every trade opens and closes inside one session, so no trade
  spans a roll).
- Session schedule: `research/edge-search/calendars/CMEGlobex_GC_sessions_utc.csv`
  (pandas_market_calendars 5.7.0, SHA-256 `1b9d342a…cb96`). Bars outside declared sessions are
  dropped and counted. Databento's 36 `degraded` dates are excluded as whole sessions.
- 15-minute bars: aggregate 1-minute bars by bar-start slot; a slot with no 1-minute bar is left
  missing (the C++ runner then marks the candle incomplete or fails closed while holding, which is
  the behaviour the production rule declares).

## Stages

- Development: trade dates 2010-07-01 to 2019-12-31.
- Evaluation: 2020-01-01 to 2026-06-30, run once per surviving arm.
- Held back entirely: 2026-07-01 onward (overlaps the project's own GC Dec-2026 sample and the
  live sampler period; reserved for prospective comparison).

## Arms

### C2: the production CRT rule, exactly as committed at `dabe30d`
Run `./build/dev/algotrader crt-clock --utc-session-schedule <schedule> --buckets
0:240,240:240,480:240,720:240,960:240 --max-hold-hours 4 --quantity 1 --fee 2.50
--slippage-bps 2` (base) and `--fee 5 --slippage-bps 10` (stress) on GC 15-minute bars, per
calendar year so that a fail-closed abort on one session does not void a decade. Instrument file:
GC, multiplier 100, tick 0.1. Additionally at `--fee 2.51 --slippage-bps 0.25` (one tick, the
observed-spread case). Controls: clock-only long/short at 02:00/06:00/10:00 ET for 4 h and the
random-direction control, both from `edge_search.py` on the same 15-minute bars.

### W1-15 and W2-15: the clock arms at 15-minute resolution
W1: long from the 18:00 ET open to the 02:00 ET open. W2: short from the **08:30** ET open to
the 16:45 ET open. 1 MGC, base/stress costs as in experiment 1. Same controls (exhaustive 8 h
anchors on the 15-minute grid are *not* run; the 32-anchor hourly table is enough and finer grids
only multiply comparisons).

### F1: London PM fix window (new, declared here because experiment 1 could not resolve it)
Short from the 09:45 ET open to the 10:15 ET open (the 30 minutes bracketing the 10:00 ET fix
start), 1 MGC. Rationale: Caminschi & Heaney (2014) document a volume and volatility burst at the
fix start and a negative drift in the fix window in 2007 to 2011; Crain et al. (2020) find the only
significantly negative London-day intervals in futures coincide with the PM fix. Counter-arm F1L
(long, same window) is run as a control, not as a candidate.

## Failure criteria

As experiment 1 (mean net ≤ 0, t < 2, negative without top 5, not above the random control's
95th percentile) for each arm in development; evaluation as before (mean ≤ 0, or < 50% of
development mean, or stress fails in both). C2 additionally fails if its base net is below the
clock-only-long control's net, because then the sweep rule subtracts value from a pure clock bet.

## Declared follow-ups (not tuning)

If any arm passes both stages, the next step is a 60-session prospective shadow log, not a paper
order. If none passes, the gold intraday programme is closed and the data is reused for the
options or FX tracks described in the review.
