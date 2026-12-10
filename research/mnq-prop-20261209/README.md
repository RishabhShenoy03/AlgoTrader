# MNQ historical sample for a prop-firm replay (2026-12-09)

Read-only work: contract details and historical bars from the IB Gateway paper session,
no orders, no subscription changes, no prop-firm enrolment. The GC sampler and its plan
were not touched.

## What is here

| Path | What it is |
| --- | --- |
| `contracts.csv` | Five MNQ contracts resolved through IBKR `reqContractDetails` (con_id, expiry, multiplier, tick, exchange) |
| `requests.csv` | Every historical request: bar size, duration, end time, RTH flag, result, bars, outcome |
| `bars/mnq-2026-12-1min-raw.csv` | **Primary sample**: Dec-2026 front month, 1-minute TRADES bars, 42,315 bars over **31 trade-date buckets** (30 complete), 2026-10-26 22:00Z → 2026-12-08 21:59Z |
| `bars/mnq-2026-12-5min-raw.csv` | Dec-2026 front month, 5-minute bars, 17,571 bars, 2026-09-09 → 2026-12-08 |
| `schedule/cme-equity-index-sessions.csv` | Expected session bounds per trade date, built from CME rules, not from the bars |
| `verification.md` / `verification.json` | Session-by-session reconciliation against that schedule, duplicates, gaps, cross-check, liquidity |
| `manifest.json` | Hashes, request parameters, contract metadata, sources, assumptions, limitations |
| `verify_mnq.py` | Re-runs the whole verification |
| `prepare_prop_input.py` | Splits the raw bars into CST/CDT prop_sim inputs |
| `probe-*/` | Every exploratory pull, kept as evidence (gitignored; hashes in `manifest.json`) |

## Contracts (IBKR, retrieved 2026-12-09)

| con_id | expiry | multiplier | tick | exchange | role |
| --- | --- | --- | --- | --- | --- |
| 815824267 | 2026-12-18 | 2 | 0.25 | CME | front month for the Oct 26 – Dec 18 window |
| 840227399 | 2027-03-19 | 2 | 0.25 | CME | next quarterly, post-roll |
| 866514785 | 2027-06-17 | 2 | 0.25 | CME | resolved for completeness |
| 893091676 | 2027-09-17 | 2 | 0.25 | CME | resolved for completeness |
| 925800444 | 2027-12-17 | 2 | 0.25 | CME | resolved for completeness |

`--exchange SMART` and `--exchange GLOBEX` both return IBKR error 200 for MNQ; `CME` resolves.
The `expiry` field is the last trade date, not the delivery month.

**The March contract is not a substitute for October.** Pulling the same 30 days on
Mar-2027 produced 42,313 bars — 27% of them zero-volume and 49% flat — because it was a
deferred month: on 2026-12-08 it traded 11,613 contracts against the December front
month's 3,266,105 (a 336× ratio, median per-minute). The sample is therefore the front
month, and any replay that crosses 2026-12-18 must stitch the Mar-2027 series and record
the seam.

## What the existing permissions allow

- **1-minute bars: yes.** 30 000-series requests return a full 30 trading days of 1-minute
  TRADES bars with extended hours (`useRTH=0`). Coverage is complete for the returned
  window; further back it degrades into partial sessions (ids 6–7 in `requests.csv`:
  ~536 bars/session in June–July against 1,380 expected).
- **5-minute bars: yes**, 6 months requested successfully on the deferred contract;
  3 months on the front month. A 1-year request exceeds this adapter's response timeout
  (id 8) rather than being refused by IBKR.
- **Market data type**: delayed entitlement only — `type 1` returns `IBKR error 354`, and
  every historical request logs `IBKR 2188` ("up-to-the-second data requires a subscription")
  while still returning bars. Historical bars are not the delayed quote feed: they carry
  exchange timestamps and are not subject to the ±15 minute quote lag.
- **Pacing**: 6 requests / 2 s and 60 / 10 min per contract; identical requests inside 15 s
  are refused. Twelve requests were made, spaced by seconds, with no refusals. The one
  failure was client-side (`--timeout` default 15 s), fixed by `--timeout 200`.
- **Contract-specific**: yes, verified directly. Over 42,313 common minutes the Dec-2026
  and Mar-2027 closes never matched; median difference −303 points (Mar above Dec, as
  cost of carry implies).

## Verification against CME's schedule

Session rules were written from CME's published hours (Sunday 17:00 – Friday 16:00 CT,
60-minute break at 16:00 CT) and the 2026 Thanksgiving holiday schedule — never inferred
from the bars — then compared with what IBKR returned.

| Check | Result |
| --- | --- |
| Bars | 42,315 |
| Duplicates / out-of-order | 0 / 0 |
| Missing minutes vs CME schedule | **0** |
| Bars outside a session | **0** |
| Bars on a weekend | **0** |
| Sessions verified | 31 (Oct 27 – Dec 8; 30 complete, first clipped) |
| 1-min aggregated vs IBKR 5-min OHLC | 8,463 overlapping buckets, **0 mismatches** |
| Thanksgiving (Thu 2026-11-26) | 1,140 bars, last 17:59Z = 12:00 CT halt ✓ |
| Day after (Fri 2026-11-27) | 1,155 bars, last 18:14Z = 12:15 CT early close ✓ |
| DST (2026-11-01) | sessions start 22:00Z before, 23:00Z after ✓ |

Standard sessions are exactly 1,380 one-minute bars (23 hours); the two holiday sessions
are 1,140 and 1,155. The DST boundary is handled by the tz database in the verifier, not by
a hardcoded offset, which is why the UTC boundary moves by an hour on 2026-11-01.

## The two arms, run separately

`prop_sim` now takes `--range-start-minutes`, so the initial balance can be anchored at the
futures session open or at the 09:30 ET cash open (930 minutes after 17:00 CT), and
`--ignore-verdict yes` to keep trading after the evaluation verdict so both arms cover the
same window.

```sh
# initial balance from the 17:00 CT session open
./build/dev/prop_sim --config configs/prop-topstep-50k.conf \
  --bars research/mnq-prop-20261209/bars/mnq-front-1min-cst.csv --contracts 1 \
  --range-start-minutes 0 --ignore-verdict yes --out /tmp/arm-open

# initial balance from the 09:30 ET cash open
./build/dev/prop_sim --config configs/prop-topstep-50k.conf \
  --bars research/mnq-prop-20261209/bars/mnq-front-1min-cst.csv --contracts 1 \
  --range-start-minutes 930 --ignore-verdict yes --out /tmp/arm-rth
```

Measured on the **27 CST trade dates** (Nov 2 – Dec 8; 26 complete plus a partial Nov 2), 1 micro
contract, assumed costs ($0.62/side, 1 tick slippage). An earlier version of this file said 22 —
that was a mis-count, corrected in `RESULTS.md` §1 together with the register of included and
excluded dates:

| Arm | Trades | Realised | Best day | Exits stop/target/close |
| --- | ---: | ---: | ---: | --- |
| Session-open IB (+0) | 26 | +$7,009 | $1,831 | 11 / 11 / 4 |
| Cash-open IB (+930) | 24 | +$5,154 | $1,540 | 2 / 2 / 20 |

**These are plumbing results, not evidence.** 27 sessions is one regime; costs are assumed;
the sample is a single contract; and the best day in the session-open arm ($1,831) exceeds
Topstep's $1,650 guidance, which lifts the effective target to $3,329 — the simulator applies
that uplift, which is exactly the kind of rule interaction the replay exists to expose.

The **Monday-long arm** cannot be run yet: its entry and exit are not defined anywhere in the
repo. The sample supports it — six Monday trade dates (2026-11-02, 11-09, 11-16, 11-23, 11-30,
12-07) with full 1-minute resolution — but two decisions must be made first: the entry/exit
instants, and whether the hold is overnight. An overnight hold is not expressible in a
Topstep account, which requires flat by 15:10 CT, so a Monday arm under those rules has to
exit inside the same session.

## What stays ambiguous at 1-minute resolution, and what the simulator does

- **Intrabar order inside each minute.** A 1-minute bar cannot say whether its high or low
  printed first. `Simulator::extremes()` assumes the **adverse extreme first**, so a minute
  that touches both stop and target is booked as a stop. This is conservative by
  construction and cannot be removed without tick data.
- **Stops that gap.** An open beyond the stop fills at the bar open, worse than the trigger,
  plus configured slippage. Entry slippage is charged in the adverse direction.
- **Fills.** Bars are trade prices, not quotes: no spread, no queue position, no partial
  fills. The cost assumptions are the only proxy, and they are labelled as such.
- **Session-close behaviour.** Positions are flattened at the firm's 15:10 CT cutoff at the
  last mark, not at a modelled auction print.
- **Both sides breaking in one minute.** The runner skips that session rather than picking a
  direction (0 occurrences in this sample).

## Simulator readiness (branch `feature/prop-firm-simulator`)

Two defects were found while running this sample and fixed on the branch:

1. **Exits were blocked by the entry cutoff.** `fill()` gated every fill on `can_trade()`,
   which closes the book at 15:08 CT — so a position could not be closed in the last two
   minutes of a session and only the session-boundary flatten could end it. Entry exposure is
   now gated; reducing a position never is. Covered by a new test.
2. **Trading stopped at the verdict, silently truncating research runs.** Correct for an
   evaluation, wrong for measuring a strategy. `Rules::stop_at_verdict` (config key
   `stop_at_verdict`, default true) makes the choice explicit; `--ignore-verdict yes` keeps
   trading. Covered by a new test.

`prop_firm_tests` is now 44 checks. Rules and intraday drawdown handling are ready for a
strategy replay in the sense that they are deterministic, tested and conservative; they are
**not** validated against a prop firm's live platform, and no strategy result above is a
validation of anything.

## Corrections and the arm test

Two counts in the first version of this file were wrong and are withdrawn in `RESULTS.md` §1:
the sample has **31** trade-date buckets (not 30) and the CST input has **27** trade dates
(not 22). Four sessions (2026-10-27…10-30) are excluded because they are CDT and the rules file
carries a single -360 offset.

The Monday-long, cash-open breakout, combined and control arms, their predeclaration, the
event-ordering review and the roll analysis are in `PREDECLARATION.md` and `RESULTS.md`; run
outputs are under `arms/`.

## Next step

Define the Monday arm (entry/exit instants, same-session or overnight), then run both arms
over the same window with `--ignore-verdict yes` and compare distributions rather than totals.
Before any prop-rule verdict is believed, the sample needs to span more than one contract and
more than one volatility regime: pull Mar-2027 forward from 2026-12-18 and stitch the seam,
recording the roll in the manifest.
