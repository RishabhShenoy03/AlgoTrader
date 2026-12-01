# Edge search, experiment 7 (volatility-managed SPY, Moreira and Muir 2017), pre-registration

Date: 2026-12-01, written before any run. Script: `scripts/edge_search_volmanaged.py`.

## Why this, and the state of the literature review behind it

The round-2 literature notes (`round2_memory_only/`) were written without web access and are
unverified this session. This experiment is chosen because its sources are among the best known
and most re-examined in the field, so the risk of mis-remembering the rule is low:

- Moreira and Muir (2017, *Journal of Finance* 72(4), "Volatility-managed portfolios"): scale
  exposure by the inverse of the previous month's realized variance; for the US market the managed
  series has a higher Sharpe and large alpha against the unmanaged series.
- Cederburg, O'Doherty, Wang and Yan (2020, *JFE* 138(1)): across 103 portfolios the gain mostly
  fails out of sample; **the market is the main survivor**, with a positive but modest real-time
  improvement.
- Harvey, Hoyle, Korgaonkar, Rattray, Sargaison and van Hemert (2018, *JPM*): volatility
  targeting raises Sharpe by roughly 0.1 to 0.2 for equities and credit, not for bonds, FX or
  commodities, and reduces drawdowns everywhere.
- Bongaerts, Kang and van Dijk (2020, *FAJ*): conditional targeting (de-risk only in high-vol
  states, little or no leverage) keeps most of the benefit with far less leverage and turnover.

The honest prior is therefore small: **+0.05 to +0.15 Sharpe at equal volatility** versus a
static SPY/T-bill mix, almost all of it from cutting exposure in volatility spikes. The test is
framed exactly as the owner's question: is there any point in doing anything other than holding
SPY, once the comparison is made at equal risk?

## Data

Yahoo SPY daily OHLC with dividends (same files and hashes as experiment 6); Yahoo `^IRX` 13-week
T-bill yield for the cash leg and for margin cost. SPY total return uses close-to-close price
return plus dividends on ex-dates.

## Rule (frozen)

1. On the last trading day of each calendar month compute RV² = sum of squared daily log returns
   of SPY over that calendar month.
2. Target weight for the coming month: w = min(cap, c / RV²).
3. c is the **only fitted parameter**: it is set once so that the *uncapped* weight c / RV²
   averages exactly 1.0 over the development window 1993-02 to 2010-12, then frozen.
4. Trade to the target weight at the first open of the new month, in whole shares on a $100,000
   base; the remainder earns the T-bill rate daily; any weight above 1 is financed at T-bill
   plus 1.5% a year (an IBKR Pro-style margin spread, declared as an assumption).
5. Two arms: **V1 cap = 1.0** (de-risk only, no leverage; the Bongaerts-style retail version) and
   **V2 cap = 1.5** (modest leverage, closer to the paper).

Costs per side as in experiments 5 and 6: IBKR Fixed commission, SEC fee on sells, 0.5 c/share
slippage (stress 2 c). Only the change in shares is traded each month.

## Stages

Development 1993-02 to 2010-12 (sets c; reported). Evaluation 2011-01 to 2026-06, run once.
Held back: 2026-07 onward.

## Benchmarks (reported, not selected from)

- SPY buy-and-hold total return.
- T-bills.
- **Equal-volatility static mix:** constant weight in SPY (remainder T-bills, rebalanced monthly,
  costed the same way) chosen so its realized volatility over the *development* window equals the
  arm's development volatility, then held fixed through evaluation. This is the fair comparison the
  literature uses; it removes the "less beta looks safer" effect.
- Average-weight static mix: constant weight equal to the arm's average weight in development.

Metrics per window: CAGR, annualised volatility, Sharpe (excess over T-bill), max drawdown, worst
calendar year, turnover (round trips per year), average and range of weights, calendar-year table.

## Failure criteria (decided now)

An arm fails evaluation if any of: Sharpe below the equal-volatility static mix's Sharpe
plus 0.05; or Sharpe below buy-and-hold's; or max drawdown not lower than the equal-vol mix's; or
CAGR below the equal-vol mix's CAGR by more than 0.5 percentage points a year. A pass that holds
only for V2 (leverage) and not V1 is reported as "requires leverage", not as a retail result.

## What this cannot show

Even a pass is a +0.1 Sharpe effect that needs decades to distinguish from noise statistically; the
point of the test is the sign and magnitude of the gain at equal risk, and whether it comes from
the two or three volatility spikes in the window (2011, 2015, 2018, 2020, 2022), which will be
shown explicitly.
