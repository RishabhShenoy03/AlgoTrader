# Edge search, experiment 14 (short-dated out-of-the-money SPY put-writing), pre-registration

Date: 2026-12-03, written before the 2-week chains were downloaded or any run made.
Script: `scripts/edge_search_put_write.py --chains <2-week file> --otm 0.05` (new `--otm` option);
data loader `scripts/dolthub_second_expiry.py`.

## Basis

"Sizing the risk: Kelly, VIX, and hybrid approaches in put-writing on index options",
Knowledge-Based Systems 2026 (https://doi.org/10.1016/j.knosys.2026.116331, abstract read via
OpenAlex): across moneyness and 0 to 5 day expirations on SPXW, ultra-short-dated far-OTM puts
delivered the best risk-adjusted returns; sizing via VIX regimes controlled drawdowns. The
volatility-risk-premium literature (Israelov and Nielsen 2015; Bondarenko 2019 for Cboe) is the
prior. Our archive cannot reach 0 to 5 days (it stores a ~2-week, a ~4-week and a ~9-week
expiration per snapshot), so the closest testable form is the ~2-week OTM put.

## Data

The 94 snapshots of experiment 12 (DoltHub, 2019-03-16 to 2026-06), each with the stored
expiration nearest 14 days ahead (9 to 19 accepted) and its put strikes within about ±12% of spot.
SPY daily closes and dividends, `^IRX`, `^PUT` (loose benchmark only; different tenor and
moneyness).

## Arm (frozen)

**S1:** at each snapshot sell one SPY put with expiration ~14 days ahead at the strike closest to
spot × 0.95 (5% OTM), fill at the bid, hold to expiry, cash-settled at max(0, K − S_T), T-bill
collateral $K × 100, $0.75 per contract; then flat until the next 4-week snapshot (so exposure is
roughly half the calendar; a declared limitation of using the existing snapshot grid).
**S2 (contrast):** same with the strike closest to spot × 0.97 (3% OTM).
Controls: SPY total return over the same spans; an equal-volatility static SPY/T-bill mix; the
4-week ATM arm of experiment 12 on the same snapshots.

## Stages and criteria

Development 2019-03 to 2022-12 (49 snapshots); evaluation 2023-01 to 2026-06 once if development
passes. An arm fails development if its Sharpe over T-bills is below the equal-vol static mix's
Sharpe + 0.05, or its max drawdown is not below SPY's, or it is negative without its five best
cycles. Evaluation: fails if Sharpe below the mix's or CAGR more than 1 point below the mix's.

## What this cannot show

Forty-nine development cycles of a short-dated short-put position contain exactly one crash
(February to March 2020); the result is dominated by whether that cycle's loss is recovered by the
premia around it. A pass is a reason to re-run on a true 2-week roll (double the cycles), not a
tradeable result.
