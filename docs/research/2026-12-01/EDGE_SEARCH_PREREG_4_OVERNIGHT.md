# Edge search, experiment 4 (equity-index overnight premium; gold intraday momentum, published spec), pre-registration

Date: 2026-12-01, written after experiment 3 closed the gold intraday track and before any
experiment-4 run. Scripts: `scripts/edge_search_overnight.py`, `scripts/edge_search.py` (arm B1).

## Why these two, and nothing else in this batch

- **Overnight premium in US equity indices** is the best-documented clock anomaly available on
  free data: Lou, Polk & Skouras (2019, JFE) for the cross-section; Knuteson (2019 to 2022,
  index level, three decades); Boyarchenko, Larsen & Whelan (2023, RFS; ES 02:00 to 03:00 ET) with
  the same authors reporting decay since 2021. It is executable on the IBKR paper account with
  two auction orders a day (buy MOC, sell MOO) in SPY or QQQ, and its cost on 100 shares is of the
  same order as the claimed effect, which makes it a genuine test rather than a formality.
- **Market intraday momentum in gold, Baltussen et al. (2021) specification.** Experiment 1 used
  hourly approximations; this is the published rule on exact 15-minute bars over ten years, and
  the two published claims (Gao et al.: nothing in gold; Baltussen et al.: GC included in
  "momentum everywhere") cannot both be right.

No other arms. The decision to stop after this batch, pass or fail, is made now.

## Data

- Yahoo `SPY` and `QQQ` daily OHLC (split-adjusted, **not** dividend-adjusted), pulled 2026-12-01
  with explicit periods; manifests committed. Opens before the early 2000s are checked for the
  "open equals previous close" artefact and years with more than 5% such days are excluded and
  listed. Ex-dividend days bias the overnight return **down** (the holder receives the dividend
  but the open gaps down); no correction is applied, so the overnight arm is conservative.
- Databento GC 15-minute bars from experiment 3 (same file and SHA-256).

## Stages

- SPY/QQQ: development 2000-01-03 to 2015-12-31; evaluation 2016-01-01 to 2026-06-30;
  2026-07 onward held back.
- GC B1: development 2010-07-01 to 2019-12-31; evaluation 2020-01-01 to 2026-06-30 (as exp. 3).

## Cost model

SPY/QQQ, 100 shares, per side: base = IBKR Fixed $0.005/share with $1.00 minimum ($1.00) plus
half a cent per share auction slippage ($0.50) = **$1.50**; stress = $1.00 + 2 cents per share
($2.00) = **$3.00**. Round-trip cost in bps is reported against notional, which varies 4× over
the sample, so the primary statistic is **basis points per trade**, not dollars.
GC B1: as experiment 1 (1 MGC; base $0.96 + 1 tick; stress $1.20 + 3 ticks).

## Arms

### O1 SPY overnight, O2 QQQ overnight
Buy 100 shares at the official close (MOC), sell at the next session's official open (MOO),
every session. Flat intraday. No filter, no sizing rule.
Reported alongside (not selected from): the intraday leg (buy open, sell close), buy-and-hold
(close to close), and the decomposition overnight + intraday = close-to-close.

### B1 GC intraday momentum, pit-close version
Signal = sign(open of the 13:00 ET 15-minute bar − previous session's 13:30 ET settlement proxy),
where the settlement proxy is the open of the previous session's 13:30 bar. Trade in the signal
direction from the open of the 13:00 bar to the open of the 13:30 bar. One trade per session,
flat otherwise. Control: random sign, 500 seeds. Also report the OLS t of the last-30-minute
return on the prior return (the paper's own statistic).

## Failure criteria (decided now)

O1/O2 fail development if: mean net bps per trade ≤ 0; t < 2.0; net after removing the 5 best
nights ≤ 0; or the intraday leg's mean is ≥ the overnight leg's mean (then "overnight" is not where
the return is, and buy-and-hold is the simpler rule). A surviving arm fails evaluation if mean
net ≤ 0, or < 50% of its development mean, or it fails at stress cost in both stages.
B1 fails development if mean net ≤ 0, t < 2.0, OLS t < 2.0, or it does not beat the random-sign
95th percentile.

## What this cannot show

Overnight returns are a market-structure regularity, not a mispricing anyone can arbitrage away
cheaply, so a pass here means "the pattern persisted through the evaluation window net of retail
costs", not "an edge exists going forward". A pass is followed by a 60-session shadow log of
MOC/MOO prices against the model, not by paper orders.
