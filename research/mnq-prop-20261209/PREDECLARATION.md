# Predeclaration: MNQ arms (written before any arm was run)

Committed before `prop_arms` existed and before any of these rules touched the sample.
Everything here is our assumption. Nothing is recovered from Reddit, and no parameter was
picked by looking at this sample's outcomes.

## Session universe and the 22-vs-30 correction

The 1-minute file contains **31 trade-date buckets**, 2026-10-27 → 2026-12-08. The earlier
report said "30 sessions" and "22 CST sessions"; both were wrong and are withdrawn here.

- 30 came from counting only complete sessions (Oct 27 – Dec 8 minus nothing) and missing the
  clipped first bucket. The file has 31 buckets; 30 are complete.
- 22 was simply a mis-count. The CST input file (`bars/mnq-front-1min-cst.csv`) contains
  **27 trade dates**, 26 complete and 1 partial.

Why the split exists at all: the prop rules file carries a single UTC offset (-360, CST), so
the series was split at the DST boundary (2026-11-01) into a CST input and a CDT input rather
than silently mis-timing one of them. Consequences:

| Group | Trade dates | Status |
| --- | --- | --- |
| Excluded from every arm | 2026-10-27, 10-28, 10-29, 10-30 (CDT) | present in `bars/mnq-front-1min-cdt.csv`, never run |
| Partial | 2026-11-02 (1,320 of 1,380 bars; first hour missing) | included; entry windows are all later in the day |
| Early close | 2026-11-26 (1,140 bars, 12:00 CT halt), 2026-11-27 (1,155, 12:15 CT close) | included; flatten deadline moves |
| Regular | the other 24 dates | included |

Eligible sessions for every arm below: **27**. The control and Monday arms need a 09:30 CT
bar; the breakout arm needs the 08:30–09:30 CT range. All 27 have both.

## Costs (both scenarios reported for every arm)

| | Commission/side | Exchange fee/side | Slippage |
| --- | ---: | ---: | ---: |
| Base | $0.37 | $0.25 | 1 tick (0.25 pt = $0.50) |
| Stressed | $0.90 | $0.60 | 3 ticks ($1.50) |

Slippage is applied adversely on both legs (buys up, sells down). Costs are assumptions; they
are not an IBKR commission schedule.

## Prop rules applied (from `configs/prop-topstep-50k.conf`)

$50,000 start, $3,000 target, $2,000 trailing end-of-day MLL that locks at $50,000, unrealised
P&L counts toward a breach, 55% consistency, 2 minimum trading days, 50 micro contracts.
**Flatten deadline: 15:10 CT (offset 1340 min from the 17:00 CT open), or one minute before
the session close when the session closes earlier** — that is what an early close changes.

## Arms

**1. Monday long.** Long at **09:30 CT (10:30 ET)** on Monday trade dates only.
Stop **50 points** below entry, target **100 points** above (2R). Exit at stop, target, or the
flatten deadline, whichever comes first. One entry per session, 1 contract, no overnight.
*Rationale:* a fixed clock time one hour after the cash open (past the opening auction) and
exactly at the end of the 60-minute initial balance, so the combined arm's overlap rule is
unambiguous. 50 points ≈ 0.19% of a ~26,900 index — a round number chosen so that $100 of
risk per contract is legible; 2R matches the breakout arm. None of these three numbers was
derived from this sample.

**2. 60-minute opening-range breakout (declared anchor: the cash open).**
Range = **08:30–09:30 CT (09:30–10:30 ET)**. First bar whose high exceeds the range high or
whose low breaks the range low enters at that edge (the bar open if it gapped through); stop
at the opposite edge, target at 2R, one attempt per session, bidirectional, exit at the
deadline. *Rationale:* "initial balance" conventionally means the first hour of the cash
session; the 17:00 CT session-open variant from the exploratory run is really an overnight
open. **Disclosure:** both anchors were already run (see `exploratory/`), and the session-open
anchor made more money in that 22…27-session window ($7,009 vs $5,154). The cash open is
chosen on the definitional argument, not on that ranking, and the exploratory results stay
labelled exploratory — the choice is *not* a fresh out-of-sample test.

**3. Combined.** Monday long takes priority. On a Monday the breakout arm is not run at all;
on other sessions only the breakout arm runs. Shared position limit **1 contract**, so the
two can never be held together. Documented here because it is a selection rule, not an
observation.

**4. Time-matched long-only control.** Long at **09:30 CT on every eligible session** with the
Monday arm's stop, target and exit. This isolates the weekday effect from the clock time.

## Execution ordering policy (conservative)

Bar data cannot order the high and the low inside a minute, and an entry bar's own range may
include prices printed **before** the fill. Policy, applied to every arm:

1. **On the entry bar only the stop may trigger, never the target.** A bar that runs to the
   target after the entry is not credited; a bar that trades back through the stop is.
2. On every later bar, the **adverse extreme is assumed first**: stop before target.
3. A stop that gaps fills at the bar open, worse than the trigger; entry slippage is adverse.
4. Both sides of the range broken in one bar ⇒ session skipped and counted.

## Modes

- **Research**: `stop_at_verdict = false` — every trade in the window is taken and reported,
  even after a hypothetical pass or breach. This is the number to compare arms on.
- **Evaluation**: `stop_at_verdict = true` — the account stops when it passes or breaches, and
  the threshold and intraday equity at every event are reported.

A pass is not a payout. Activation fees, funded-account rules, payouts and their fees are not
modelled anywhere in this repository and nothing here measures them.

## Window inspection status

The 27 sessions have already been inspected: the two exploratory breakout runs used them, and
the daily P&L of both is in `exploratory/`. The **Monday 09:30 CT rule, its 50/100-point
levels, the control and the combined rule were not evaluated before this file**, but the
window itself is in-sample and no result from it can be called out-of-sample.
