# Edge search, experiment 2 (daily, long sample), pre-registration

Date: 2026-12-01, written after experiment 1's development stage failed all arms and before any
experiment-2 run. Script: `scripts/edge_search_daily.py`.

## Data

Yahoo `GC=F` daily bars 2000-08-30 to 2026-12-01, 6,589 rows, CSV SHA-256
`487d3bae0f7e5b31eb03abd3aace78080898b4804e36eb65a27a8a668beb77a4`, pulled with explicit
`period1/period2` (a `range=max` request silently returned monthly granularity and was discarded).

Semantics, verified against the 2024 to 2026 hourly bars (603 overlapping sessions):
- daily **open = the 18:00 ET Globex session open** (median difference $0.00, 86% within $0.50);
- daily **close matches no hourly bar**; it is closest to the 13:00 to 14:00 ET region (median
  $2.60 from the 13:00 bar close) and is taken to be the COMEX settlement, which is not a traded
  price;
- daily high/low match the full Globex session (93% / 80% within $0.50).

Consequences: the only executable daily price is the open. Any rule here trades **open to open**.
"Close" is used only to form signals. The series is an unadjusted vendor stitch, so each roll
injects a gap of roughly the contango (gold is almost always in contango); this biases long
positions upward by on the order of 1 to 3% per year. It cannot be removed exactly without the
roll calendar; the script reports an estimate (sum of open-vs-previous-close gaps exceeding 0.75%
in the last five business days of Jan/Mar/May/Jul/Sep/Nov, the months before active delivery
months) and the strategy's P&L both with and without those days.

## Stages

- Development: 2001-09-03 to 2015-12-31. Evaluation: 2016-01-01 to 2026-11-27. Run once, only if
  the arm passes development.

## Cost model (per side, 1 MGC): base $0.96 fee + 1 tick slippage + adverse rounding; stress $1.20 + 3 ticks.
Positions are held across days without re-trading; costs are charged only when the position
changes.

## Arm T1: 12-month time-series momentum (Moskowitz, Ooi, Pedersen 2012, single asset)

On the last trading day of each calendar month, compute `sig = close(t) − close(t − 252 trading
days)`. If `sig > 0` be long 1 MGC, if `sig < 0` be short 1 MGC, from the **next session's open**
until the following month-end's next open. Unscaled (the paper's 40% volatility scaling is
omitted because position size is one contract). No other parameters.

Reported alongside, not selected from: always-long 1 MGC (buy-and-hold, same open-to-open
accounting), the fraction of months long, long-only months vs short-only months P&L, and the
predictive regression of next-month open-to-open return on `sign(sig)` with its t-statistic.

## Failure criteria

T1 fails development if any of: mean monthly net ≤ 0; t-statistic of monthly net < 2.0; the
predictive regression t < 2.0; net after removing the estimated roll-gap contribution ≤ 0; or
the short months' net is ≤ −(long months' net) (that is, the result is entirely a long-gold bet,
in which case always-long is the simpler explanation).

If it passes, evaluation fails if: mean monthly net ≤ 0; or mean < 50% of development mean; or
the predictive regression t < 1.0 (lower power on 131 months is acknowledged).

## What this cannot show

~170 months of development and ~130 of evaluation give a handful of independent 12-month
signals; even a passing result is weak, and the roll bias and vendor stitch make the absolute
level of long-side returns unreliable. This is a replication attempt of a published family on
one instrument, not a search.
