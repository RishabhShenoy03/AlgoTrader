# Edge search, experiment 12 (cash-secured SPY put-writing, Cboe PUT methodology), pre-registration

Date: 2026-12-01, written before any chain data was downloaded beyond coverage probes.
Script: `scripts/edge_search_put_write.py`. Data loader: `scripts/dolthub_chains.py`.

## Basis

The Cboe S&P 500 PutWrite Index (PUT) sells one-month at-the-money S&P 500 puts, fully
collateralised with T-bills, rolled monthly at expiration; its 30-year record (roughly equal return
to the S&P 500 with about two thirds of the volatility; Bondarenko 2019 for Cboe; Israelov and
Nielsen 2015 on the decomposition into equity beta plus volatility premium) is the most persistent
documented premium accessible to a small account. The point of this experiment is twofold and in
this order: **(1) engine validation**: a home-built put-write engine on free option chains must
reproduce the published PUT index's monthly returns before any strategy claim is made; **(2)**
whether put-writing on SPY beats SPY buy-and-hold at equal risk, net of retail costs, in the
available window.

## Data

- DoltHub `post-no-preference/options`, table `option_chain` (date, symbol, expiration, strike,
  call/put, bid, ask, implied vol, Greeks), SPY coverage from 2019-02-09 to 2026-11-30. Snapshot
  cadence is checked first; if snapshots are not daily, the roll uses the first snapshot on or after
  each monthly expiration and that is stated. Quotes are end-of-day bid/ask.
- SPY daily OHLC and dividends (Yahoo, on disk); `^IRX` T-bill yield; `^PUT` daily index level
  (Yahoo, 1996 to 2026) as the validation target; `^VIX` for the regime split.

## Rule (frozen; mirrors PUT with SPY as the underlying)

1. On each monthly expiration Friday E_k (third Friday; if the exchange is closed, the prior
   session), after the previous put expires and settles, sell one SPY put expiring E_{k+1} at the
   strike closest to and not above the SPY close on E_k. Fill at the **bid**. Hold to expiry.
2. Settlement at E_{k+1}: payoff = max(0, K − S_close) per share × 100, treated as cash
   settlement at the close (physical assignment on SPY is approximated; stated).
3. Collateral: $K × 100 held in T-bills (`^IRX`), accrued daily; premium added to collateral.
4. Costs: $0.65 commission + $0.10 exchange/regulatory per contract per side (sell side only when
   held to expiry; an expiring in-the-money put incurs no closing commission but the assignment is
   approximated as cash). Stress: fill at bid − $0.05.
Contrast arm (frozen): the same with the put whose delta is closest to −0.30 (a common
practitioner choice; reported, not preferred unless it beats ATM by ≥ 0.1 Sharpe in both stages).

## Amendment after the data probe (2026-12-01, before any strategy run)

The DoltHub archive stores only three expirations per snapshot (about 2 weeks, about 4 weeks and
about 2 months ahead) and 10 to 27 strikes around the money. The monthly-at-monthly-expiry roll is
therefore not reconstructible from it. The construction is changed to the closest faithful form:
a **rolling 4-week cycle**: on each roll date (first snapshot on or after the previous option's
expiration, starting 2019-03-15) sell the put with the stored expiration nearest to 28 days ahead
(21 to 35 accepted) at the strike closest to and not above spot, hold to expiry, settle at that
expiration's SPY close, roll. Thirteen cycles a year instead of twelve; the option is a weekly-
series contract when the 4-week date is not a monthly. Validation is per cycle against the
`^PUT` index return over the same calendar span (correlation across cycles ≥ 0.90, mean absolute
difference ≤ 0.5 pp per cycle). Costs, collateral, stages and criteria are unchanged. The loader is
`scripts/dolthub_roll_chain.py`; the monthly loader and its partial outputs are kept for the record.

## Validation milestone (must pass before any strategy statement)

Monthly return series of the engine's ATM arm versus `^PUT` monthly returns over the same months:
correlation ≥ 0.90 and mean absolute difference ≤ 0.5 percentage points per month. If this fails,
the engine or the data is wrong and the experiment stops there.

## Stages

Development 2019-03 to 2022-12 (includes the 2020 crash and the 2022 bear). Evaluation 2023-01 to
2026-06, run once. 2026-07 onward held back.

## Benchmarks

SPY total return; T-bills; equal-volatility static SPY/T-bill mix (weight set on the development
window); `^PUT` itself.

## Failure criteria (decided now)

Development: fail if Sharpe (excess over T-bills) < the equal-volatility static mix's Sharpe +
0.05, or max drawdown ≥ SPY's. Evaluation: fail if Sharpe < the equal-vol mix's, or CAGR below the
mix's by more than 1 point a year. Report the 2020-03 month explicitly.

## What this cannot show

Seven years is a short window for a premium whose payoff is dominated by rare drawdowns; the
validation milestone is the durable output. The published 30-year record is the prior; this test
checks whether a retail SPY implementation tracks it and whether it beat equal-risk beta since 2019.
