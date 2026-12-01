# Edge search, experiment 8 (diversified futures trend and carry, volatility targeted), pre-registration

Date: 2026-12-01, written before any run. Script: `scripts/edge_search_trend_carry.py`.
Literature basis (round-2 notes, unverified online this session, but the rules below are the standard
published forms): Moskowitz, Ooi and Pedersen (2012, JFE) time-series momentum; Hurst, Ooi and
Pedersen (2017, JPM) century of trend; Baz, Granger, Harvey, Le Roux and Rattray (2015, SSRN
2695101) triple EWMA crossover; Koijen, Moskowitz, Pedersen and Vrugt (2018, JFE) carry; Harvey et
al. (2018, JPM) volatility targeting; Baltas and Kosowski (2013/2020) on vol estimation and
correlation; critiques Kim, Tse and Wald (2016), Goyal and Jegadeesh (2018), Huang, Li, Wang and
Zhou (2020). The investable record (SG Trend Index) over 2010 to 2025 is roughly 0.2 to 0.4 Sharpe
net, which sets the realistic bar.

## Data

Databento `GLBX.MDP3` `ohlcv-1d`: continuous front (`.v.0`) and second (`.v.1`) by volume for 23
products plus GC from the first pull (manifest `results/databento/basket_20261201T130535Z/`,
`continuous_raw_symbol_map.json` from the free symbology endpoint). Returns are chained on the
front contract; on a roll day the return is computed from the previous day's close of the *new*
contract (yesterday's `.v.1`) when it is the same instrument, otherwise the day is dropped and
counted. Carry uses `.v.0` and `.v.1` closes and the months between their expiries (from the raw
symbols). No price adjustment is applied to levels; signals use chained log returns.

## Universes (fixed now)

- **U1 (primary, 10 markets, 5 classes):** ES, NQ (equities); ZN, ZB (rates); 6E, 6J (FX); CL
  (energy); GC, HG (metals); ZC (grains).
- **U2 (selection check, the other 10):** RTY, YM, ZF, 6B, 6A, NG, SI, ZS, ZW, LE. Reported with
  the same code; if U1 and U2 disagree in sign, the result is a universe artefact.
Micro contracts did not exist for most of the sample; prices come from the parent contracts and
costs from the micro where one exists (MES, MNQ, M6E, MCL, MGC, MHG) and from the full-size
contract otherwise (ZN, ZB, 6J, ZC).

## Arms

### T1 Trend (primary)
For each market and day: for spans (8,24), (16,48), (32,96): x = (EWMA_short − EWMA_long of
price) / rolling 63-day std of daily price changes; y = x / rolling 252-day std of x; u = y ·
exp(−y² / 4) / 0.89. Forecast f = mean of the three u. Position (contracts, fractional) =
capital × 15% × IDM × (1/N) × f / (σ_ann × multiplier × price), with σ_ann the EWMA (32-day span)
of daily returns annualised, IDM = 2.0 fixed, N = 10. Gross leverage capped at 4× capital. Trade
only when the target differs from the current position by more than 10% of the average absolute
position (buffer). Daily signals, next-day execution at the open.

### TC1 Trend + carry (contrast)
Carry forecast per market = annualised carry / σ_ann, where carry = (F_front − F_second) /
F_second × 12 / months_between, smoothed with a 90-day EWMA and clipped to ±2 forecast units;
rates markets use the same formula (price basis). Combined forecast = 0.5 × trend + 0.5 ×
carry forecast (each standardised to unit scale by its own 252-day std before combining). Same
sizing, buffer and costs.

### Controls (reported, never selected from)
- **Long-only vol-scaled:** f = +1 for every market (Kim, Tse and Wald).
- **Random sign:** 1,000 paths; each market's forecast sign is randomised each month; same sizing.
- **TSH:** f = sign of the expanding-window mean return from 2010-07 (Huang et al.).
- Per-market gross Sharpe table for T1 and TC1.

## Costs
Per side: commission and fees $0.96 (micros) or $2.51 (full size) plus one tick of slippage:
MES $1.25, MNQ $0.50, ZN $15.625, ZB $31.25, M6E $1.25, 6J $6.25, MCL $1.00, MGC $1.00, MHG $1.25,
ZC $12.50. In fractional-contract accounting the cost per unit of notional is the round-trip
cost divided by the contract notional on the day. Stress: 3 ticks. Reported at 1× and 3×.

## Stages
Development 2010-07-01 to 2018-12-31 (the first 8.5 years, themselves out of sample relative to
the papers). Evaluation 2019-01-01 to 2026-06-30, run once if T1 passes development; 2026-07
onward held back.

## Failure criteria (decided now)
Development: T1 fails if net Sharpe (1× costs) < 0.3; or not above the random-sign 90th
percentile; or not above long-only vol-scaled by 0.15; or fewer than 7 of 10 markets with positive
gross trend Sharpe; or 2014 not positive; or turnover above 6 round trips per market per year.
Evaluation: fails if net Sharpe < 0.3 at 1× or < 0.15 at 3×; or 2022 not positive; or below the
random-sign 90th percentile; or U2 has the opposite sign of net Sharpe.
TC1 is judged by the same thresholds plus: it must beat T1's Sharpe by ≥ 0.1 in both stages to be
preferred, otherwise carry is reported as not adding.

## Amendment after run 1 (2026-12-01, mechanics only)

Run 1 (`trend_carry_dev_20261201T132659Z`) produced 59 round trips per market per year, far above
the declared 2 to 6, because the buffer width was sized off the current target (which collapses
when the forecast is near zero) and trades went to the target rather than to the buffer edge. Run
2 sizes the buffer as 10% of the position at the trailing-252-day mean absolute forecast and trades
to the buffer edge (the standard Carver construction). Signals, sizing, universe, costs and
criteria are unchanged. Run 1 is kept as evidence; run 2 is the one judged against the criteria.

## What this cannot show
Ten markets deliver roughly two thirds of the diversification of the 50 to 70 in the papers; a
Sharpe standard error near 0.3 over 8 years means only large effects are detectable. Fractional
contracts overstate what a $25k to $100k account can hold; an integer-contract run at $100k with
the declared multipliers is reported alongside and the gap is part of the result.
