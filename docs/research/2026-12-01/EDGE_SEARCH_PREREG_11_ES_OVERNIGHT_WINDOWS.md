# Edge search, experiment 11 (equity index futures overnight windows), pre-registration

Date: 2026-12-01, written before any run. Script: `scripts/edge_search_overnight_windows.py`.

## Basis (memory-only this session; the papers are well known)

Boyarchenko, Larsen and Whelan (2023, *Review of Financial Studies*, "The overnight drift"): ES
earns a disproportionate share of its return in the hour around the European open (about 02:00 to
03:00 ET), stronger after negative US cash sessions; the same authors reported in 2026 (NY Fed
Liberty Street Economics) that the effect has been close to zero since 2021. Bondarenko and
Muravyev (2023, *JFQA*, "Market return around the clock"): ES returns 2004 to 2018 concentrate in a
few overnight hours while US cash hours net to about zero. The retail cost hurdle for one MES is
small (about $2.2 per side including one tick, ~0.7 bp on a $30k contract), so a 1 to 2 bp hourly
drift is testable, and the published decay gives a sharp expectation for the evaluation window.

## Data

Databento `GLBX.MDP3` `ohlcv-1h` for `ES.v.0`, `NQ.v.0`, `ZN.v.0` (front by volume), 2010-06 to
2026-12, bars open-stamped; converted to the project format. Session grid: 18:00 ET to 16:00 ET
bar starts (23 slots). Days with any missing bar inside a window are skipped and counted; bar-to-
bar jumps above 0.5% intra-session (possible roll glitches) exclude the window.

## Arms (frozen; ET bar-start clocks; entry and exit at bar opens)

- **N1 ES European-open hour:** long from the 02:00 open to the 03:00 open, every session.
- **N1c conditional:** N1 only when the prior US cash session (09:00 open to 16:00 open of the
  previous trade date) was negative.
- **N2 ES full overnight:** long from the 16:00 open (cash-close proxy) to the next 09:00 open.
- **N3 NQ European-open hour:** as N1 on NQ (same clock, no separate tuning).
Controls: the same windows on ZN (placebo); the ES hour-of-day table over the development stage
(23 slots, Bonferroni cutoff 0.05/23); a random-hour control (random 1-hour window per session,
500 seeds); the US cash-hours window 09:00 to 16:00 long (the "nothing happens in cash hours" leg).

Sizing 1 MES (multiplier 5; NQ via MNQ, multiplier 2) with costs $0.96 + one tick per side
($1.25 MES, $0.50 MNQ); stress three ticks. P&L in dollars and bps of notional.

## Stages

Development 2010-07-01 to 2018-12-31 (inside the papers' samples). Evaluation 2019-01-01 to
2026-06-30 (which the papers' authors describe as the decay period), run once per arm that passes
development. 2026-07 onward held back.

## Failure criteria (decided now)

Development: an arm fails if mean net bps per trade ≤ 0; or t < 2.0; or net without the 5 best
trades ≤ 0; or not above the random-hour control's 95th percentile; or the ZN placebo shows the
same sign with t ≥ 2 (then it is a clock artefact of the data, not an equity effect). Evaluation
(one run): fails if mean net ≤ 0, or < 50% of development mean, or stress net ≤ 0 in both stages.

## Amendment after run 1 (mechanics and one criterion wording)

Run 1 (`overnight_windows_dev_20261201T133836Z`) could not evaluate N2 because the window code
required contiguous slots inside one session; N2 spans the 17:00 break and is now implemented as
"16:00 open of day i to 09:00 open of day i+1", skipping gaps longer than four calendar days and
moves above 8% (roll guard). The ZN placebo criterion is judged on the **gross** t-statistic: ZN's
one-tick cost ($15.6) dominates its hourly P&L and made the net placebo "significant" purely from
cost. Arms, clocks, costs and the other criteria are unchanged; run 1 is kept.

## What this cannot show

A development pass reproduces the papers; the question of interest is evaluation. Because the
authors have already published the decay, a failed evaluation is the expected outcome and is
itself the finding; a pass would be surprising and would need a prospective shadow window before
anything else.
