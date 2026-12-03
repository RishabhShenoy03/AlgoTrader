# Pre-registration: "Monday long" and "60-minute initial-balance breakout" on NQ/MNQ, with a prop-firm rules overlay

Date: 2026-12-03, written before any backtest of these rules was run. Branch
`research/reddit-monday-ib-2026-12` (based on `feature/prop-firm-simulator` @ `0bfa0e2`).
Backend: `scripts/monday_ib_backtest.py`; tests: `tests/monday_ib_tests.py`; prop rules: DeepSeek's
C++ layer (`src/PropFirm.cpp`, reviewed below) and a line-for-line Python port used for the
path-dependent multi-start simulations, cross-checked against the C++ events on a sample.

## Status of the source idea

The Reddit post ("Stupid Simple Algo Strategy I Made... And It Works") was **not readable in this
session** (web quota exhausted). The only description available is the owner's summary: a Monday
long trade and a 60-minute initial-balance breakout, entry and risk rules undisclosed. Everything
below is therefore **our interpretation**, not a replication, and nothing here claims to reproduce
the author's screenshot. Every rule choice marked (A) is our assumption.

## Starting state and prior exposure

- Repo: `feature/prop-firm-simulator` builds and its 16 tests pass (39 prop-rule checks).
- Data: Databento `GLBX.MDP3` `ohlcv-1m`, `NQ.v.0` (front by volume), 2022-01-02 to 2026-11-30,
  1,739,602 bars, 1,271 trade dates, 20 contract intervals; RTH has 390 bars on 1,222 of 1,267 days
  and the 09:30 to 10:30 ET window is complete on every day. SHA-256 and roll intervals in
  `results/monday-ib/data_manifest.json`. MNQ is price-identical to NQ; costs are MNQ's. (A)
- Prior exposure in this project: NQ hourly 2010 to 2018 (experiment 11, a 02:00 ET window), NQ
  daily 2011 to 2018 (experiments 8 and 10). No opening-range or Monday rule has been run on any
  NQ data here, and no 2019+ NQ intraday data was examined. Publicly, opening-range breakouts on
  NQ/ES have been tested extensively (Fetna 2026 pre-registered; QuantConnect NQ ORB; Zarattini et
  al.), mostly null net of costs; "Monday" effects are a classic calendar literature with a
  documented decay. The Reddit author's own development window is unknown, so no period is
  pristine with respect to the idea; the split below is pristine only with respect to this project.

## Review of the DeepSeek prop-rule layer (done before this run)

Correct as implemented: realised vs unrealised equity, real-time breach on unrealised (adverse
intrabar extreme first), EOD-trailing MLL that never falls and locks at the start balance,
contract cap in traded units, fees per side, daily-loss lock as non-fatal, consistency uplift,
minimum days, forced flatten at session close, pass/fail finality. Defects or gaps found:
1. **No DST handling**: a fixed UTC offset is used for the 17:00 to 15:10 CT session, so across a
   multi-year series the session boundaries are off by one hour for about eight months a year.
   Fixed here with an optional `session_tz` (tz database), regression-tested at a DST boundary.
2. **Runner diverges from the simulator on rejected fills**: `tools/prop_sim.cpp` marks a position
   active even when `Simulator::fill` rejects it (after 15:08 CT, after a verdict), so its trade
   counts can be wrong. Fixed to consult the simulator's position; tested.
3. **The runner's "opening range" is anchored at the Globex session open (17:00 CT)**, not the
   cash open; for an "initial balance" rule that is a misreading. The Python backend anchors at
   09:30 ET; the runner gains a `--range-open-minute` option.
4. Topstep figures (target $3,000, MLL $2,000 trailing EOD, consistency 55%, 2 days, 5 minis)
   are DeepSeek's reading of help-centre articles retrieved 2026-12-01; **I could not re-verify
   them online in this session.** The consistency percentage in particular has changed over time
   (50% is also cited publicly); it is a config input and both values are run as a sensitivity.
Nothing in the layer places orders; the IBKR path is untouched.

## Frozen specification

Common (all arms): instrument NQ front-month prices, MNQ economics ($2 per point, tick 0.25 =
$0.50) (A); 1 contract per trade, one position at a time (A); session clock America/New_York via
the tz database; RTH 09:30 to 16:00 ET; **all positions exit at the open of the 15:58 ET bar**
(A, inside Topstep's 15:08 CT entry cutoff and 15:10 CT flatten); no entries on days where the
09:30 bar is missing; a bar touching both stop and target in the same minute is a **stop** (A);
a gap through a stop fills at that bar's open (A); exits at stops are market orders with one
tick of slippage, targets fill at the limit (A). Costs (A, MNQ, not Topstep's figures): base
$0.37 commission + $0.25 exchange and NFA per side plus one tick slippage on market fills; stress
$0.62 + three ticks. Roll: continuous front by volume; trades never span a roll because all are
intraday RTH.

### Arm M: Monday long
Every Monday with a 09:30 bar: buy at the 09:31 bar open (A: the first bar's open is not
observable until it prints; one-minute delay). Stop at entry − 0.5 × previous session's RTH range
(A); no target; exit 15:58. If Monday is a holiday, no trade (A: the next day is not treated as
Monday).

### Arm B: 60-minute initial-balance breakout
IB = high and low of the 60 one-minute bars 09:30 to 10:29 ET. From 10:30, enter long at the next
bar's open after the first one-minute **close** above the IB high, short after the first close
below the IB low (A: close-based trigger removes intrabar ambiguity). Stop at the IB midpoint (A);
target at entry ± 1.0 × IB range (A); exit 15:58; one trade per day; no entry after 14:00 ET (A);
skip the day if IB range is below 0.2% or above 2.0% of price (A, declared before the run).

### Arm C: combined
Arm M and Arm B together with one-contract, one-position limits: on Mondays the Monday long takes
the morning; an IB signal is acted on only when flat (so a long IB break while the Monday long is
open is ignored, and a short IB break does not close the Monday long) (A). Signals are logged
whether or not they are acted on.

### Controls (reported, never selected from)
- Always-long 09:31 to 15:58 every day, and the same by weekday (the day-of-week table).
- Always-long Mondays only (Arm M without the stop).
- Random-entry with Arm B's stop/target geometry: a random direction at 10:30 on every eligible
  day, 500 seeds.

## Amendment 1 (2026-12-03, after the first development run, before any evaluation run)

The first development run (`research/monday-ib/runs/dev_20261203T034402Z`, kept) traded 15 Monday
"holidays": CME Globex runs a half session to 13:00 ET on cash-market holidays (MLK Day,
Presidents' Day, Memorial Day, Juneteenth, 4 July, Labor Day), so bars existed and the
"no trade on a holiday Monday" rule was not enforced; those trades exited at the last bar
(`data_end`). The rule is now implemented as stated: any session without the 15:58 ET bar is
skipped for all arms and counted (`early_close_or_holiday`). No other change; the development
stage is re-run and the first run's numbers are superseded, not selected between.

## Stages

Development 2022-01-03 to 2024-06-28. Evaluation 2024-07-01 to 2026-06-30, run once per arm that
passes development. Held back 2026-07 onward.

## Failure criteria (decided now)

Development: an arm fails if mean net per trade ≤ 0; or t < 2.0; or net without the 5 best
trades ≤ 0; or (Arm M) it does not beat the always-long-Monday control; or (Arm B) it does not
beat the random-entry 95th percentile; or (Arm C) it does not beat max(M, B) by ≥ 10%.
Evaluation: fails if mean net ≤ 0, or < 50% of development mean, or stress-cost net ≤ 0 in both.

## Prop-firm simulation protocol

Rules file `configs/prop-topstep-50k.conf` (DeepSeek, flagged above) with `session_tz =
America/Chicago`, MNQ, 1 contract. Fixed start dates: the first session of every calendar month
in each stage (30 development starts, 24 evaluation starts). Each start runs until pass, fail or
the end of the stage. Reported per stage: pass rate, fail rate, unresolved, days to pass, breach
events and forced liquidations, and the overlap between consecutive windows (median window length
divided by the 1-month spacing). Overlapping windows are **not** independent trials and are not
described as such. Fees: the monthly Combine fee ($85 to $95, DeepSeek's figure) is reported as a
cash line against the simulated outcome but not modelled as a rule. Funded-phase payout economics
are **not modelled** (insufficient verified rules).

## What this cannot show

Four and a half years of one instrument, two of them for evaluation, is a small sample for daily
rules; a pass is a reason for prospective shadow observation, not evidence of a durable edge, and
a prop pass rate is a historical simulation under one firm's published numbers, not a forecast.
