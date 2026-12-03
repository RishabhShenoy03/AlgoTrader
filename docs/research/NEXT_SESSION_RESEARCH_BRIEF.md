# Research brief for a fresh session (web-search quota needed)

Start a new Claude Code session in `~/projects/AlgoTrader` and paste:

> Read `docs/research/NEXT_SESSION_RESEARCH_BRIEF.md` on branch `research/edge-search-2026-12`, then do the
> web research it asks for. Do not run backtests; write findings to `docs/research/<date>/round3_verified.md`
> with URLs, authors, dates, sample periods, and "source claims" separated from "interpretation". Push the
> branch as RishabhShenoy03.

## Context in one paragraph

Twelve pre-registered experiments on this repo (see `docs/STRATEGY_REVIEW_2026-12-01.md` §5b to §5g and
`docs/research/2026-12-01/EDGE_SEARCH_PREREG_*.md`) tested gold intraday rules (CRT, session windows,
PM-fix window, intraday momentum), SPY overnight premium, daily SPY Bollinger mean reversion,
volatility-managed SPY, diversified futures trend and carry, cross-sectional carry/momentum, month-end
flow windows, ES overnight hours, SPY put-writing, and a Monday/initial-balance breakout on NQ with a
Topstep-rules overlay. Pattern: published effects reproduce in gross terms and die against retail costs
or against a static allocation. Data on disk (free or already paid): Databento 1-minute GC/MGC/MCL
2010-2026 and NQ 2022-2026; hourly ES/NQ/ZN 2010-2026; daily all-expiry or front-two for 23 futures
2010-2026; SPY/QQQ daily 1993-2026 with dividends; SPY 4-week put chains 2019-2026 (DoltHub); Cboe PUT
and VIX daily. IBKR paper account: delayed data only. Costs: MES/MNQ/MGC/MCL ~$1/side + 1 tick; SPY
$1 + 0.5 c/share; XSP/SPY options $0.75/contract.

## 1. Verify (these were written from memory without web access; confirm or correct each)

1. `docs/research/2026-12-01/round2_memory_only/*.md`: every number tagged [approx]/[M]/[L]. Priority:
   SG Trend Index yearly returns 2010-2025; Koijen et al. carry Sharpes by class (Table 2); Hurst-Ooi-
   Pedersen net Sharpe by decade; Cederburg et al. 2020 market-only result; Boyarchenko et al. 2026 NY Fed
   post on overnight-drift decay; Etula et al. 2020 month-end magnitudes; Fetna 2026 SSRN 7428398 ORB.
2. Cboe PUT index methodology (exact: SPX ATM one-month puts sold at monthly expiration, T-bill collateral,
   strike rounding rule) and Bondarenko 2019 figures, to interpret experiment 12's validation (our 4-week
   SPY engine: correlation 0.935 to PUT, level 0.15 pp per cycle lower).
3. Topstep 50K rules were re-read from help.topstep.com on 2026-12-03 (confirmed: $3,000 target, $2,000
   trailing-EOD MLL, 55% consistency of profit target, best day locks 3:10 PM CT, 2 min days, 5 mini/50
   micro, optional $1,000 DLL; funded payout consistency 40% and 3 trading days). Check fees and the
   Express Funded payout schedule only.

## 2. Find NEW, testable, mechanically defined ideas (we can test these at once with data on disk)

Constraints: must survive a retail round trip of 1 to 5 bps (micros) or a holding period long enough
that cost is irrelevant; no discretionary chart reading; prefer peer-reviewed or pre-registered sources
2020-2026 and failed replications. For each: paper, exact rule, magnitude per trade in bps, trades per
year, post-publication evidence, and which of our datasets can test it.

Targets:
- NQ/ES 1-minute: anything beyond ORB and last-30-minute momentum, e.g. VWAP-anchored rules with published
  tests, "first 5-minute direction" (Zarattini-type) with independent replication, pre-announcement
  positioning (Kurov et al.), post-FOMC intraday drift (2:00 PM to close), options-expiration-day effects
  (OPEX, quarterly triple witching, 0DTE-era pinning), month-end/quarter-end last-hour rebalancing flows.
- Gold 1-minute 2010-2026: London AM/PM auction (post-2015) effects, Shanghai open, US data releases
  (CPI/NFP) post-announcement drift in gold specifically, COMEX settlement (1:30 PM ET) window.
- Daily futures (23 markets): skewness/"crash premium" in commodities, basis-momentum (Boons & Prado 2019),
  hedging-pressure (COT positioning) signals, volatility-of-volatility, 52-week high momentum in futures,
  term-structure slope timing, seasonality in energy/ags with documented out-of-sample tests.
- SPY/QQQ daily: option-implied signals from free data (VIX term structure VIX/VIX3M, put/call), the
  "Fed cycle" even-week pattern (Cieslak-Morse-Vissing-Jorgensen) through 2026, turn-of-month in the
  2010-2026 US sample (the 2024 FRL "disappearing" paper), pre-holiday, overnight-vs-intraday decomposition
  post-2019 with costs.
- Options (SPY/XSP, DoltHub chains): short-dated put-write vs monthly, delta-targeted strikes, VRP timing
  by VIX level; find the strongest independent (non-vendor) tests.
- Announcement calendars we lack: a free, citable source of historical FOMC, CPI, NFP release dates and
  times 2010-2026 (BLS/Fed schedules), needed for any announcement-day test.

## 3. Report format

One section per idea: Source | Exact rule | Magnitude and frequency | OOS/replication | Testable here
(dataset) | Expected net at our costs | Biggest reason it fails. End with a ranked top 5 to pre-register.
Do not fabricate citations; mark anything not opened as snippet-only.
