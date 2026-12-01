# Edge search, experiment 10 (cross-sectional carry and momentum across 23 futures markets), pre-registration

Date: 2026-12-01, written before any run. Script: `scripts/edge_search_xs_carry_mom.py`.

## Basis (standard forms; literature notes are memory-only this session)

Koijen, Moskowitz, Pedersen and Vrugt (2018, JFE) "Carry": within each asset class, long the
high-carry third and short the low-carry third, monthly, 1/σ weighted; diversified carry Sharpe
around 1 gross in-sample, with commodities and equities the strongest classes and FX the weakest
after 2008. Asness, Moskowitz and Pedersen (2013, JF) "Value and momentum everywhere": 12-month
return skipping the most recent month, ranked within class, long top third short bottom third,
monthly. Gorton, Hayashi and Rouwenhorst (2013) and Szymanowska et al. (2014): the futures basis
(backwardation) predicts commodity returns. Critiques: McLean and Pontiff (2016) decay (~50%
post-publication); Baltas (2019) crowding of convergence premia; FX carry roughly flat since 2008.
Expected: diversified long-short Sharpe of 0.3 to 0.6 net is the realistic bar, not 1.0.

## Data

Experiment 8's daily front/second continuous series for 23 markets plus GC (chained front returns;
carry from front and second closes and months between expiries). Classes: equity (ES, NQ, RTY,
YM), rates (ZN, ZB, ZF, ZT), FX (6E, 6B, 6J, 6A, 6C), energy and metals (CL, NG, GC, SI, HG, PL),
agriculture and livestock (ZC, ZS, ZW, LE, HE).

## Arms (frozen)

- **X1 Carry (cross-sectional within class):** on the last trading day of each month, rank markets
  within each class by annualised carry (90-day EWMA of (F_front − F_second)/F_second × 12/months);
  long the top third, short the bottom third of each class (a class with 4 markets: long 1, short 1;
  with 5: long 2, short 2; with 6: long 2, short 2). Each leg sized to equal ex-ante volatility
  (position ∝ 1/σ_ann, 32-day EWMA), class risk weights equal, total ex-ante volatility targeted at
  10% a year, rebalanced monthly, held one month.
- **X2 Momentum (12-1, cross-sectional within class):** same construction with the ranking
  variable = total chained return over months t−12 to t−2 (skip the most recent month).
- **X3 Carry + momentum, 50/50 risk.**
Controls: time-series carry (sign of own carry, same sizing), time-series 12-1 momentum, class-neutral
random ranking (500 seeds), and the equal-risk long-only basket.

Costs: per round trip per contract as in experiment 8 (micro where exists, one tick slippage;
stress three ticks); monthly turnover reported.

## Stages

Development 2011-07 (first month with 12 months of history) to 2018-12. Evaluation 2019-01 to
2026-06, run once per surviving arm.

## Failure criteria (decided now)

Development: an arm fails if net Sharpe (1× costs) < 0.3; or not above the random-ranking 90th
percentile; or fewer than 3 of 5 classes with positive gross Sharpe for that arm. Evaluation:
fails if net Sharpe < 0.3 at 1× or < 0.15 at 3×; or below the random-ranking 90th percentile.
X3 must beat max(X1, X2) by ≥ 0.1 in both stages to be preferred.

## What this cannot show

23 markets in 5 classes is a small cross-section (ranks of 4 to 6 per class); the published results
use 10 to 24 per class. Rates carry from the price basis is a rough proxy. A pass is a persistence
result for a published premium through 2026 at retail costs; it is not an edge nobody knows about.
