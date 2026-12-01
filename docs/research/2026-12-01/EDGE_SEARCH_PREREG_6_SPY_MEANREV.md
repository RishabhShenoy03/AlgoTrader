# Edge search, experiment 6 (daily SPY Bollinger mean reversion), pre-registration

Date: 2026-12-01. Proposed by the project owner; rules frozen here before any run.
Script: `scripts/edge_search_meanrev.py`.

## Source of the idea and prior exposure

A Reddit r/algotrading post (unverified, headline and drawdown figures inconsistent) describing
"buy SPY on a close below the lower Bollinger Band, sell on a close above the middle band". Treated
as an idea source only. Public prior exposure: Bollinger and RSI(2) mean reversion on SPY has been
published since about 2008 (Connors and others), so no period after 2008 is pristine with respect
to the idea. Project exposure: SPY daily data has been used only for the overnight arms of
experiments 4 and 5 (2000 to 2015 development); no mean-reversion rule has been examined.

## Data

- Yahoo `SPY` daily OHLC with dividend events, pulled 2026-12-01 (manifest and dividends CSV
  committed). Opens in 1993 to 1994 are unreliable (10 to 14% of days have open equal to the prior
  close), so the sample starts 1995-01-03.
- Cash yield: FRED `DTB3` (3-month T-bill, discount basis) if retrievable; otherwise cash earns
  zero and that is stated.

## Rule (frozen)

1. After each close, compute the mean and population standard deviation of the last 20
   completed closes (today's included).
2. If flat and today's close < mean − 2 × SD, buy at the **next session's official open**.
3. If long and today's close > mean, sell at the **next session's official open**.
4. Otherwise hold the current state. One position, long only, no leverage.

Sizing: shares = floor($50,000 / signal-day close) at entry; whole shares. Dividends with an
ex-date after the entry date and on or before the exit date are credited (the position is held
at the prior close). While flat, cash accrues DTB3 / 360 per calendar day on $50,000 (reported
with and without this credit). No interest on cash while long (the $50k is in the position).

Costs per side: IBKR Fixed $0.005 per share, minimum $1.00, maximum 1% of trade value; SEC fee on
sells (0.00278%); slippage base 0.5 cents per share at the open auction, stress 2 cents.

## Stages

- Development: signals from 1995-01-03, trades through 2012-12-31.
- Evaluation: 2013-01-01 to 2026-06-30, run once if development passes.
- Held back: 2026-07-01 onward.

## Benchmarks and controls (reported, not selected from)

- SPY buy-and-hold total return on $50,000 over the stage (price plus dividends, no costs).
- Cash (DTB3) over the stage.
- Exposure-scaled buy-and-hold: buy-and-hold total return × the strategy's fraction of days long.
- Random-entry control: the same number of entries as the strategy, placed on random sessions,
  exited by the same "close above the 20-day mean → next open" rule, same sizing and costs,
  500 seeds; the strategy's percentile against the seed distribution of total net.

Metrics: trades, mean and t of net per trade, win rate, total net, net without the 5 best trades,
exposure, longest hold, worst trade, maximum drawdown of daily mark-to-market equity (long days
marked at the close), CAGR of strategy equity versus buy-and-hold, by-year table.

## Failure criteria (decided now)

Development fails if any of: mean net per trade ≤ 0; t < 2.0; net without the 5 best trades ≤ 0;
total net not above the random-entry control's 95th percentile; or total net ≤ exposure-scaled
buy-and-hold (the rule is then just intermittent beta).
Evaluation (one run) fails if: mean net ≤ 0; mean < 50% of the development mean; or stress-cost
net ≤ 0 in both stages.

## What this cannot show

A pass says that buying a 2-SD 20-day dip in SPY and selling the recovery to the mean beat
random timing and intermittent beta, net of retail auction costs, over the stated windows. It
does not bound the tail: the failure mode (buying into a sustained fall) is sampled in 2008 and
2022 but cannot be assumed to be bounded by them. The next step after a pass is a shadow log of
MOO fills against official opens, not a live allocation.
