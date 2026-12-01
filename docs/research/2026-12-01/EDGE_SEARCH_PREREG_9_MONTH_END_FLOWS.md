# Edge search, experiment 9 (month-end institutional flow windows in Treasuries and equity index futures), pre-registration

Date: 2026-12-01, written before any run. Script: `scripts/edge_search_month_end.py`.

## Basis (memory-only this session; verify before quoting magnitudes)

Etula, Rinne, Suominen and Vaittinen (2020, *Review of Financial Studies* 33(1), "Dash for cash:
monthly market impact of institutional liquidity needs"): Treasury returns are elevated in the
final trading days before month-end and reverse in the first days after; equities show the mirror
image. McConnell and Xu (2008, *FAJ*): the turn-of-month window (last trading day through the
third of the next month) carries essentially all US equity excess return historically; a 2024
*Finance Research Letters* paper (title recalled as "The disappearing turn-of-month effect") reports
the US effect fading after 2001. The mechanism (month-end cash needs and rebalancing) is structural
and the holding periods are several days, which makes a 1.5 bp retail round trip immaterial. These
are the only candidates from the round-2 review whose per-trade magnitude plausibly exceeds costs
by an order of magnitude; gold is included only as a placebo.

## Data

Daily continuous front-contract series for ZN, ES and GC (chained log returns, experiment 8's
builder; Databento `GLBX.MDP3`). Sessions = exchange trading days present in the data.

## Arms (frozen; "t" indexes trading days relative to the last trading day of the month, L)

- **E1 Treasuries pre-month-end:** long ZN from the close of L−8 to the close of L−1 (7 sessions).
- **E2 Equity turn-of-month:** long ES from the close of L−1 to the close of L+3 (4 sessions).
Reported controls (not candidates): E1 inverted after month-end (short ZN L to L+3); E2's
pre-window (ES from L−4 to L−1); both arms applied to GC as a placebo; and a random-window control
for each arm (a window of the same length starting on a random session of the same month, 500
seeds).

Sizing: $100,000 notional per position (fractional contracts), so results are in bps of notional.
Costs per round trip: ZN $2.51 + one tick ($15.625) per side on the contract notional; ES via MES
$0.96 + $1.25 per side; applied per $100k as (cost per contract × $100k / contract notional).
Stress: three ticks.

## Stages

Development 2010-07 to 2018-12 (102 months). Evaluation 2019-01 to 2026-06 (90 months), run once
per arm that passes development.

## Failure criteria (decided now)

Development: an arm fails if mean net return per event ≤ 0; or t < 2.0; or it does not exceed the
random-window control's 95th percentile of total net; or the gold placebo shows an effect of the
same sign at least as large (then it is a calendar artefact of the sample, not a flow effect).
Evaluation: fails if mean net ≤ 0, or < 50% of the development mean, or stress-cost net ≤ 0 in both
stages.

## What this cannot show

~100 events per stage give t-statistics that can detect a 10 bp effect only if its dispersion is
below ~50 bp; Treasury 7-day moves are of that order, so the test is adequately powered for the
published magnitude and not for anything smaller. A pass is a persistence result for a published
flow effect, with the usual caveat that publication (2020) precedes the whole evaluation window
except its first year.
