# Independent strategy review: CRT gold candidate and what to test next

Date: 2026-12-01 (Singapore). Reviewer: Claude (Fable 5.1), working from `origin/feature/execution-recovery` @ `dabe30d`.
Research appendices (verbatim agent outputs, with their own access caveats) are in `docs/research/2026-12-01/`.

> **Access caveat for all web research.** The research agents could run web searches but could not fetch full pages (HTTP fetch was blocked in the sandbox). Every external claim below is therefore sourced from search-engine extracts of the named page, not a full read. URLs are given so you can verify the load-bearing ones. Nothing was fabricated; where a source could not be located or opened it is marked as such.

---

## Executive summary

1. **The CRT engine is sound; the CRT evidence is not.** The code at `dabe30d` does what the brief says (verified line by line and with a synthetic probe; 15/15 tests pass here). But the +$4,295 result is 39 trades, a mean of $110 per trade, on a sample that has already been used to develop and reject four earlier CRT variants. The t-statistic is roughly 0.2 to 0.7 depending on per-trade dispersion I cannot measure (no trade file is committed). The sign flips at about **3.4 bps per side (~14 ticks), not the 3.97 bps stated in `GC_QUOTE_OBSERVATION.md`** (that document's fee term is wrong by about 10×). Public cost-aware tests of the same setup family (108 variants across 7 markets including gold; a 563-trade XAUUSD replication where all 22 trading hours were negative; a 3,179-trade NQ sweep test at PF 1.02) all land at or below break-even. **Recommendation: stop developing CRT; keep the engine.**
2. **The project's binding constraint is data, not ideas.** Every candidate, including a proper CRT holdout, needs multi-year full-Globex 15-minute bars that the IBKR paper account cannot supply (roughly two years, paced, per-contract). The one zero-cash route to a 2010-to-now GC/MGC/MCL dataset of known provenance is Databento's one-time $125 new-account credit (expires in 6 months). Nothing else free is both multi-year and intraday.
3. **Primary candidate to test: a clock-only gold session-window rule on MGC**, two pre-registered arms, one trade per day, no free parameters. It is the best-documented gold intraday regularity (peer reviewed through 2015; two 2026 follow-ups say "gross yes, net no"), it is also the baseline that any gold intraday strategy must beat, it produces ~250 observations a year so it falsifies fast, and MGC's all-in cost (~$0.96 commission per side plus a ~2-tick spread) is a known, small hurdle.
4. **Contrasting alternative: market intraday momentum on MGC** (Baltussen et al. 2021 specification, two close definitions). Same data, same engine, opposite logic (continuation not drift), and the literature is in direct tension on gold, so either answer is informative.
5. **Do not paper trade CRT further.** A paper run cannot confirm a $110-per-trade edge on any practical horizon (~1,300 trades to reach t = 2), and the delayed-data sampler cannot observe the assumption the result actually depends on (target fills on a touch).
6. **One next action:** create a Databento account, run `metadata.get_cost` for `GLBX.MDP3` `ohlcv-1m` on `GC.FUT`, `MGC.FUT`, `MCL.FUT` from 2010-06-06 to today (this quotes a price and spends nothing), and report the figure. If it fits inside the free credit, pull it and freeze the hash. Everything below is blocked until that exists.

---

## 1. Review of the current CRT candidate

### 1.1 Repo state at the start of this review

| Item | Observed |
| --- | --- |
| Path in brief | `~/Desktop/projects/AlgoTrader` does not exist on this machine. The local clone is `~/projects/AlgoTrader`. |
| Local branch | `main` @ `761f1bf` (2026-10-26), five commits, a C++ portfolio skeleton. Working tree: `include/Bar.hpp` modified (2 lines). No CRT, IBKR or docs content. |
| Remote | `origin` = github.com/RishabhShenoy03/AlgoTrader. After `git fetch`, 20 branches. `origin/main` is also at `761f1bf`; **none of the CRT or paper-execution work is on main.** |
| Review tip | `origin/feature/execution-recovery` @ `dabe30d` (2026-12-01 10:49 +08). It is a descendant of every CRT branch, so it is the superset. Inspected in a detached worktree; no branch was changed. |
| Data / results | `results/` is git-ignored. **No GC bars, schedule file, trades.csv, sampler CSV or journals exist on this machine.** No sampler process, systemd unit or IB Gateway runs here; the docs place them on a Raspberry Pi (`/home/rish/...`, aarch64, user systemd unit). Nothing was touched. |
| Build and tests | `cmake --preset dev` and `ctest --preset dev` on `dabe30d`: **15/15 passed** (includes `crt_clock_tests`, 33 scenarios). IBKR adapter tests not built here (no SDK). |
| Synthetic probe | One fabricated 92-bar session run through `crt-clock` with the production flags: 5 candles, 4 pairs, the 14:00 ET pair skipped (`hold would cross a session` = 1), a clean target touch booked as $1,000 pre-slippage → $815 net. Probe files are in the job tmp dir, not the repo. |

Consequence: everything below about the *rules* is verified from code. Everything about the *reported numbers* is verified only to the extent they are recorded in commit messages and docs; no trade was reproduced.

### 1.2 Implementation trace (`src/CrtClock.cpp` @ dabe30d)

| Stage | What the code does | Matches brief/doc? |
| --- | --- | --- |
| Session schedule | `--utc-session-schedule` CSV of `[start_utc, end_utc)` windows on the 15-min grid, ordered, non-overlapping, ≤ 24 h. **Any bar outside a declared window is a fatal error**, so the operator must pre-filter the export to the schedule. That pre-filter is not in the repo. | Doc says "drop bars from other sessions before running". Verified. Tooling gap. |
| Candles | `--buckets 0:240,240:240,480:240,720:240,960:240` = minutes from each session's UTC start. Each candle needs all 16 slots exactly once, on grid. The 14:00 to 17:00 ET tail is not a candle. | Verified. |
| Pairing | Only adjacent buckets in the same `session_id`: (18,22)→entry 02:00 ET, (22,02)→06:00, (02,06)→10:00, (06,10)→14:00. | Verified. |
| Signal | Exactly one boundary breached (`swept_low XOR swept_high`) and close strictly inside both. Double sweep and boundary close are counted skips. | Verified. (`skipped_close_outside` counter broken at `e7f4bd4`, fixed in `0100bac`; decisions unaffected.) |
| Entry | Entry bar = `sweep.end_utc + 15 min`, must exist exactly. Skipped if a position is open, if the sweep closed while a position was open, if entry date ≥ cutoff, if the raw open is at/beyond stop or target, or (since `a9c552c`) if the *slipped, tick-rounded* fill is at/beyond stop or target. | Verified. The last rule removed 2 trades in the stress run. |
| Hold limit | `entry_epoch + 4 h ≤ session end`, else skipped. **The 14:00 ET pair can never trade.** | Verified by probe. The strategy has exactly three entry clocks: 02:00, 06:00, 10:00 ET. 10:00 ET is NY morning and coincides with the London PM fix window. |
| Exit loop | Starts on the entry bar. Stop first on ties; gap through stop fills at the worse open; target fills at the target on a touch; time exit at the close of the 16th observed bar. Missing bar / data end / cutoff while holding **aborts the run**. | Verified. |
| Costs | Entry `open × (1 + d·slip)` rounded adversely to 0.1; exit `ref × (1 − d·slip)` rounded adversely. **Target exits are charged slippage and adverse rounding** even though a resting limit cannot fill worse than its price. | Verified by probe. Conservative on target price, optimistic on touch-equals-fill. |
| P&L | `net = gross_pre_slippage − slippage − 2·fee`. Equity = fixed notional (~$400k) plus realised net; drawdown realised-only against notional. | Verified. Drawdown % against notional is not meaningful for futures; against ~$20k margin it is ~20× larger. |
| Timezone/DST | glibc tz database, tested at both 2026 transition instants. In UTC-session mode the schedule itself carries the DST shift; the code does not check that it does. | Verified in code; **schedule file not available.** The sample spans the 2026-11-01 fall-back. |
| Bar timestamps | `IbkrBroker::historical_bars` uses `formatDate=2` (epoch of bar **start**); code treats `bar.date` as slot start. | Verified. No off-by-one look-ahead. |

**Look-ahead:** none found. **Bar-order ambiguity:** stop-first, pessimistic. **Duplicated costs:** none. **P&L arithmetic:** reconciles. **Omitted trades:** only the 2 stress-run rejections, which were losers, so rejection improved stress from −$21,480 to −$20,580. Both numbers should be reported.

### 1.3 Discrepancies between brief, docs, commits and code

1. **"Overnight" is the full Globex trading day**; one of the three entry clocks (10:00 ET) is a daytime trade.
2. **Stress result has two values**: −$21,480 (39 trades, `e7f4bd4`) and −$20,580 (37 trades, `a9c552c`). The brief quotes only the latter.
3. **"39 trades over 43 sessions" is unverifiable and probably wrong.** 43 sessions is the count for the earlier regular-hours export (to 2026-11-27). The overnight export ends 2026-11-20T05:00Z; the actual session count is not committed anywhere.
4. **Fee bps in `GC_QUOTE_OBSERVATION.md` §8 is wrong by ~10×.** "3.97 bps all-in (3.359 slippage + 0.61 fees)": $2.50/side on ~$414k notional is 0.06 bps. All-in break-even is about **3.4 bps per side**.
5. **The exploratory doc records rules but no results.** The headline numbers exist only in commit messages and one audit note; no committed trade list, session count, win rate or exit breakdown.
6. **Data provenance is a chain of assertions.** Input hash "reported by the data operator"; the schedule, its hash, sources and excluded dates are required but not committed.
7. **Documentation drift**: `CrtBacktest.hpp` and `write_crt_report` still describe the AAPL-era bar-count runner.
8. **IBKR delayed futures data is 10 minutes, not 15** per IBKR's own FAQ ([delayed market data timing](https://www.interactivebrokers.com/support/faq/content/delayed-market-data-timing-1112366071)). The sampler's default `delay_offset=900` therefore brackets roughly T+5 min rather than T. The design records the offset per row, so this is recoverable in analysis; do not change the running sampler.

### 1.4 Cost sensitivity: what 2 bps and 10 bps per side mean

From the committed aggregates (gross pre-slippage $11,380; slippage $6,890 at 2 bps and $32,470 at 10 bps; fees $195; 39 trades, 78 sides), assuming adverse rounding averages half a tick per side:

| Quantity | Value |
| --- | --- |
| Implied average GC price in sample | ≈ $4,110 to $4,170 |
| 2 bps per side | ≈ $83 ≈ **8.3 ticks** |
| 10 bps per side | ≈ $414 ≈ **41 ticks** |
| Break-even slippage, same trade list | ≈ $143/side ≈ **3.3 to 3.4 bps ≈ 14 ticks** (all-in with $2.50 fee ≈ 3.4 bps) |
| Mean net per trade, base / stress | +$110 / −$556 |
| IBKR actual GC all-in (commission 0.85 + COMEX 1.65 + NFA 0.01) | **$2.51 per side**, so the $2.50 assumption is right by coincidence ([IBKR futures commissions](https://www.interactivebrokers.com/en/pricing/commissions-futures.php), [COMEX fees](https://www.interactivebrokers.com/en/accounts/fees/COMEX.php)) |

Interpretation:
- CME's own liquidity data puts GC top-of-book at **1 tick during almost all hours** including Asia ([CME 2018](https://www.cmegroup.com/education/articles-and-reports/liquidity-of-comex-gold-and-silver-is-excellent-during-asia-hours)); MGC averaged ~2 ticks in 2025 ([CME 2025](https://cmegroup.com/openmarkets/metals/2025/Asias-Growing-Gold-Demand-Fuels-Surging-Derivatives-Market.html)). So 8.3 ticks per side is not optimistic about *spread*; it is optimistic about **fills**: targets on a touch, time exits at the printed close, no fast-market stop slippage. No bps number fixes those.
- 10 bps (41 ticks, ~$4 of price) is a news-spike scenario, useful only as a bound.
- **Changing costs changes the trade list** via the `fill_beyond` rule (39 vs 37 trades). Any cost sweep must report the trade count at each level.
- The 06:00 to 10:00 ET candle routinely contains the 08:20 ET COMEX open and 08:30 ET US data; the 10:00 ET entry sits on the London PM fix. Both are documented information-driven volatility windows (Elder, Miao & Ramchander 2012; Caminschi & Heaney 2014), the regime least favourable to fading a sweep.

### 1.5 The quote sampler: what it can and cannot tell you

Can establish: a distribution of **quoted** top-of-book spread in ticks for GC Feb-2027 around 02:00/06:00/10:00 ET over 10 sessions; a lower bound on the minimum spread.

Cannot establish: execution cost of the backtested trades (different month, different weeks, different liquidity regime); market time (no exchange timestamp; lag nominal and, per IBKR, 10 not 15 minutes); fill probability at a resting target; stop slippage in fast markets; depth or queue position. Two small biases: a locked quote (`bid == ask`) is classified `ok` with spread 0; each sample is a fresh 4-second connection whose first delayed tick can be stale.

Bottom line: a median quoted spread of 1 to 2 ticks would confirm 2 bps is a generous spread assumption. It does not move the break-even question, which is dominated by fill assumptions the sampler cannot see.

### 1.6 Is there evidence of an edge?

- **Sample:** 39 trades, one contract month, ~7.5 weeks, the fifth look at the same tape (after AAPL 16-bar, GC 09:30/13:30 4H, GC 2H dev, GC 2H eval, all negative or unmeasurable).
- **Mean net per trade:** +$110. For plausible per-trade SDs on a one-lot GC 4-hour range trade ($1,000 to $3,000), **t ≈ 0.2 to 0.7**; 95% interval on the mean spans ±$300 to ±$900.
- **Trades needed for t ≈ 2** at mean $110, SD $2,000: **~1,300**, about five years at ~5 trades/week.
- **Concentration, drawdown, long vs short:** cannot be assessed; no trade file. Equal long/short win *counts* say nothing about P&L concentration.
- **Sign stability:** +$4,295 at 2 bps, negative beyond ~3.4 bps, −$20,580 at 10 bps. By the project's own `RESEARCH.md` standard, "execution modelling is central to the hypothesis", i.e. not yet a strategy result.
- **External priors (Appendix A):** ProEA, 108 CRT+CISD variants, 7 markets incl. gold, 2018 to 2026, rules hashed before running: "a coin flip" before costs, 9/108 positive after costs in-sample, best in-sample versions lost out of sample. `edge-or-myth-crt` (GitHub, XAUUSD 2020 to 2026, Dukascopy bid/ask, trade CSVs published): 563 trades, −0.061R/trade, PF 0.89, **all 22 trading hours negative**; the *inverted* rule (trade the breakout) was the best of 32 variants and the author attributes it to gold's uptrend. ripbacktest NQ sweep reversal: 3,179 trades, PF 1.02, negative without its 10 best trades. MQL5 18-year gold study: London breaks of the Asian range **continued** on 54% of days. No forum thread with a positive, logged CRT backtest was found on futures.io, Elite Trader, Forex Factory or r/algotrading.

**Verdict:** engine careful, accounting honest, evidence indistinguishable from noise on a re-used sample, resting on the simulator's most optimistic fill assumption, and contradicted by every large public test of the same family.

---

## 2. Alternative strategies

Full source tables with claims separated from interpretation are in Appendices A to C. This section condenses them to what matters for ranking. All costs below use the IBKR schedule retrieved 2026-12-01 (Appendix B, Part 2): GC $2.51/side, MGC $0.96/side, MCL ~$0.80/side, MES $0.61/side all-in; NFA fee is $0.01 until 2027-06-30.

### 2.1 Established families

**A. Gold session-window drift (overnight vs intraday).** Sources: Blose, Gondhalekar & Kort (2018, J. Econ. & Finance): COMEX front-month gold overnight returns significantly positive and day returns negative, multi-decade, both bull and bear regimes. Caminschi & Heaney (2014, JFM): PM-fix (10:00 ET) volatility/return burst, 2007 to 2011. Follow-ups: Wu & Pinsky (2026, *Commodities*, 9 commodity ETFs 2007 to 2025): overnight means positive for 8 of 9 incl. GLD but **no robust net outperformance after multiple-testing correction and costs**; vazxanana (GitHub PR #875, Nov 2026, pre-registered, "FAIL 0 of 3"): Asia-long about +0.03R/trade before costs, negative after, at $0.30/oz round trip; Yura Trading (Jul 2026, tick data 2019 to 2021): PM-to-AM fix drift +$0.90/oz/night decaying to ~$0 by 2021, all 36 cost-inclusive CFD variants lost. ES cousin: Boyarchenko, Larsen & Whelan (2023, RFS) 02:00 to 03:00 ET drift, which the same authors report **"close to zero since 2021"** (NY Fed Liberty Street, Jul 2026). Mechanism: clientele/order-flow segmentation across Asian, London and NY sessions; fix-related flows. Fails when: fix reform (2015), participants arbitrage the window, costs exceed a sub-$1/oz drift. **Rules (mine, fully specified):** see §3. Data: 15-min full-session bars, multi-year. Turnover: 1 round trip per day. Cost sensitivity: the whole question. Engine: a time-window runner (small addition). IBKR: trivially executable; delayed quotes irrelevant for a clock rule.

**B. Market intraday momentum.** Gao, Han, Li, Zhou (2018, JFE) SPY first-30 predicts last-30; their working paper **found nothing in gold or crude**. Baltussen, Da, Lammers, Martens (2021, JFE): 60+ futures incl. GC 1984 to 2020 (session 08:20 to 13:30 ET), "momentum everywhere", gamma-hedging mechanism. Replications: SPY effect flat since ~2013 (Temperance Capital; Vortex; Firmtape, blogs); Aalto thesis 2025: pattern exists in 20 futures 2008 to 2024 but mostly not feasible after costs. Fails when: no close-concentrated hedging flow (gold has little), high-frequency arbitrage. Data: 15-min bars; one regression per day. Engine: trivial. Cost: one round trip per day over a 30-minute window; expected gross move is small, so it is a test of whether the coefficient is non-zero at all.

**C. Opening range breakout.** Zarattini & Aziz (2023) QQQ/TQQQ and Zarattini, Barbon & Aziz (2024) stocks: positive, but no spread, no slippage, no holdout, 4× leverage, and the stock result depends on a relative-volume filter with no futures analogue. Independent futures tests, 2024 to 2026: Fetna (SSRN 7428398, pre-registered 225 cells, 9 futures **incl. GC and CL**, 16 years): median gross edge −0.01 tick, −$6.49M at $25 RT, the best cell fails a random-anchor control; QuantConnect NQ pre-registered live-order test: failed all three registered conditions; Trading Edge Journal ES 192-cell grid: all negative in holdout; Mesfin (arXiv 2605.04004) MNQ 14 families incl. ORB, MGC secondary: none passed. **The field has already falsified this at retail costs for exactly this universe.**

**D. Time-series momentum / trend.** Moskowitz, Ooi, Pedersen (2012); Hurst, Ooi, Pedersen (2017). Critiques: Huang, Li, Wang, Zhou (2020, JFE): per-asset evidence weak in and out of sample; Boubaker et al. (2021): commodity TSMOM "vanishes after 2009" (SR 0.07, 2010 to 2018); Kurth, Eisler, Rej, Bouchaud (2026 WP): fast trend decayed since 2009, worst in small-tick contracts like GC. For a single gold contract, 12-month trend is confounded with gold's drift and gives ~12 signals a year. Not falsifiable on a hobbyist horizon.

**E. Decay calibration.** McLean & Pontiff (2016): −26% out of sample, −58% post publication. Chen & Zimmermann; Falck, Rej, Thesmar (2022): Sharpe roughly halves after publication. Chen & Velikov (2023): average anomaly nets ~4 bp/month after costs. Prior for any intraday rule after halving and costs: zero.

### 2.2 Practitioner ideas from less prominent sources (Appendix B, Part 1)

| Idea | Source (date) | Claim | Independent check | Verdict |
| --- | --- | --- | --- | --- |
| GC Asian-range (20:00 to 00:00 ET) breakout | Unger Academy contest entry (Sep 2026); exits, costs, start year unstated | $423k, PF 1.33, 2,859 trades, $148/trade (~1.5 ticks) | apurv-wicko open-data XAUUSD test (Nov 2026, CC-BY data): +0.02R after costs over 1,091 trades; MQL5 (Nov 2026): "lost 2016 to 2021, small profits after 2022" | Edge ≈ cost; only as a null exercise |
| Gold long Asia / short London-NY | vazxanana PR #875 (Nov 2026, pre-registered) | +0.03R/trade before costs; FAIL 0 of 3 after | CBS thesis 2019 (Sharpe 1.61 gross, below market net); MQL5 Asia-long PF 1.15 to 1.19 (vendor) | The honest version of family A; use as baseline |
| London-open breakout on gold (03:00 to 08:00 London range) | MQL5 (Oct 2026); parameters chosen on 2023 to 2025 | PF 1.37, 715 trades; 157-trade holdout PF 1.61 | BacktestingMax: 5 of 18 London-breakout tests profitable; apurv-wicko: −0.04R after costs over 895 trades | Overfit-prone; priors near zero |
| ES/MES overnight gap fill | BacktestingMax (2020 to 2025) | PF 1.01 to 1.07; costs took $8,190 of $10,505 gross on MES; all lost 2024 to 2025 | Fill-rate marketing (67 to 84%) vs PF ~1.0 with a stop | "Win rate is not expectancy" exhibit |
| GC day-direction filter → GDX overnight ("Golden System") | Elite Trader thread 294870 (~2015) | In-sample Sharpe 1.95 → 0.65 out of sample | Kinlay (2021): effects "likely no longer important" | Decayed |
| 15-min GC volatility breakout with 100-day score | Algo Trading Lab Substack (Oct 2026) | $161,900 over 24 years on 1 GC (~$6.7k/yr), in market 0.87% of time | None; two load-bearing parameters undisclosed | Not reproducible |
| Friday 14:15 CT buy / Sunday 18:15 CT sell, SMA(107) filter | Relaxed Trader (sells systems) | Results in images only; times grid-searched | Build Alpha: related rule "nearly wiped out years of gains" on 2026-01-30 gap; QuantConnect thread: worked "until 2012" | Decayed, selected |
| VWAP 2-sigma reversion ES | CrossTrade (vendor) | "PF 1.2 to 1.6", no sample | aegis-futures-lab: MES n=20,936, worse than random | Skip |

Red flags common to the positive claims: best-of-N selection after the fact, undisclosed costs, no trade logs, gold's 2020 to 2025 bull market doing the work for long-only rules. The three sources with open data or pre-registration all found roughly zero after costs.

### 2.3 Simple baselines

- **Buy-and-hold MGC** over the same window (price return only; collateral yield and roll roughly net out at current rates). 2020 to 2025 gold compounded roughly +200%; 2026 YTD about −16 to −19% (Appendix B, Part 3). Any long-biased gold rule must be compared to this.
- **Random-entry control**: same stop, target, session window and cost model as the candidate, random direction and random entry bar, 500 seeds, report the candidate's percentile. This is the control CRT has never been run against. (Tharp/Basso random entry with wide trailing stops is a long-vol drift test and will look good in a bull market; use it only with the candidate's own exits.)
- **Random-anchor control** for any clock rule: the same window length anchored at a random time of day (Fetna's design).
- **Clock-only arm**: for CRT specifically, "always long at 02:00/06:00/10:00 ET for 4 hours" and "always short" with the same costs. If CRT's $4,295 does not beat both, the sweep rule added nothing.

---

## 3. Ranking and recommendation

### 3.1 Research-priority ranking

Scoring (1 worst to 5 best) is my judgement from the evidence above; it is explicitly not a ranking by reported return.

| Rank | Candidate | Evidence quality | Known decay | Data feasible now (free) | Realistic cost hurdle | Falsification speed | Engine work | Overall |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 1 | **Gold session-window drift, MGC, clock-only** | 4 (peer reviewed, gold-specific, 2026 nulls) | documented, informative | 4 (after Databento pull; 2 yrs via IBKR) | 2 ticks + $0.96/side vs a sub-$1/oz drift | 5 (~250 obs/yr) | small | **High** |
| 2 | **Market intraday momentum, MGC, two closes** | 4 (JFE, tension on gold) | SPY version dead; futures unclear | 4 | low turnover window | 5 | trivial | **High** |
| 3 | Overnight-vs-intraday, MES or SPY | 4 (JFE; ES drift collapsed per authors) | strongly documented | 5 | low | 5 | small | Medium (not gold; mostly a replication of a known collapse) |
| 4 | ORB, MGC or MCL, with random-anchor control | 3 | already falsified for GC/CL pre-registered | 4 | high | 4 | small | Low-medium (cheap replication of a null) |
| 5 | Put-write / covered call on XSP (asset-class expansion) | 5 (30+ yr indices) | mostly beta + VRP | 3 (DoltHub 2019+, OptionsDX) | low (monthly) | 1 (12 obs/yr) | large (chains, settlement) | Medium as an *engine-validation* project, low as an edge test |
| 6 | CRT GC overnight (current) | 1 | n/a (never positive out of sample anywhere) | 2 | sign flips inside plausible band | 1 (~1,300 trades for t=2) | none | **Lowest** |
| 7 | 12-month trend on GC; TOM; carry; pairs; 0DTE; crypto on IBKR | 2 to 4 | heavy | varies | varies | 1 | varies | Not for this setup (see Appendix D) |

### 3.2 Primary candidate: gold session-window drift on MGC (clock-only)

**Hypothesis (plausible reason it might work):** gold's intraday return is not uniform across the Asian, London and New York sessions because order flow is segmented by clientele and anchored by the London fixes and US data releases; the published pattern is positive overnight/Asian-hours returns and flat-to-negative London/NY-hours returns. **Reason it may not:** the fix was reformed in 2015, the pattern is public since at least 2014 to 2018, two 2026 tests find it does not survive costs, and the ES analogue decayed to zero after publication.

**Frozen rule set (declare before any run; two arms, no other variants):**

| Item | Arm 1 "Asia long" | Arm 2 "NY short" |
| --- | --- | --- |
| Instrument | MGC, front month by volume, roll 3 business days before first notice (never hold into FND) | same |
| Entry | Buy 1 MGC at the open of the first 15-min bar at or after **18:00 ET** session open (market order; model fill = open + 1 tick + slippage) | Sell 1 MGC at the open of the first 15-min bar at or after **08:30 ET** |
| Exit | Sell at the open of the 15-min bar starting **02:00 ET** (8 h hold) | Buy at the open of the 15-min bar starting **16:45 ET** (last bar before the 17:00 ET halt) |
| Stop | None in the primary arm (a clock rule). Secondary diagnostic only: record MAE | same |
| Days | Every session with a declared schedule; skip sessions with a missing bar at entry or exit (count skips); skip CME holidays and early closes from `pandas_market_calendars` `CMEGlobex_GC` | same |
| Sizing | 1 contract, fixed; report $ per trade and per-trade R using the trailing 20-day median 8-h range as R | same |
| Fees | Base: $0.96/side (IBKR 0.25 + COMEX 0.70 + NFA 0.01). Stress: $1.20/side | same |
| Slippage | Base: 1 tick per side ($1) plus adverse tick rounding. Stress: 3 ticks per side | same |
| Benchmarks | Buy-and-hold MGC same period; random-anchor arm (same 8 h length, random start, 500 seeds); Arm 1 vs Arm 2 vs "always long 24h" decomposition | same |

Session clocks are defined in America/New_York via the tz database (the existing `et_local_from_utc`), and the 08:30 ET choice is deliberate: it is after the 08:20 COMEX open and on the US data release minute, so Arm 2 tests the "NY session is negative" claim without front-running a known volatility spike. Both windows and both anchors are fixed now; they are not to be moved after seeing results. If you want a third arm later, it is a new experiment with a new output directory.

**Market, data, sessions:** MGC (10 oz, tick 0.1 = $1, 18:00 to 17:00 ET, 60-min halt). Data: Databento `GLBX.MDP3` `ohlcv-1m` resampled to 15-min, bar open-stamped, per-contract months with your own volume roll (see §4); cross-checked against IBKR 15-min TRADES for the trailing two years and against yfinance `MGC=F` 60-day windows. Schedule: `pandas_market_calendars` export, hashed and committed with sources.

**Development / evaluation split (audited):** This project has only ever examined GC 2026-09-29 to 2026-11-27 (and AAPL). The literature has examined gold through roughly 2021 (Yura), 2025 (Wu & Pinsky) and November 2026 (vazxanana). So no period is pristine with respect to the *idea*; the honest split is: **development 2010-06 to 2021-12** (frozen rules, used once to compute the base and stress numbers and the controls), **evaluation 2022-01 to 2026-06** (one run, after the development note is committed), and a **prospective shadow window from 2026-12 onward** that nobody has seen. Record every run, including the two arms' development results, in a results manifest with input hashes, commit, and command, as `scripts/research.py` already does for AAPL.

**Predetermined failure criteria (write into the development note before running):**
- Development: an arm is dropped if its base-cost mean net per trade is ≤ 0, or its t-statistic < 2.0 over the development period, or it does not beat the random-anchor arm's 95th percentile. Both arms can fail; that is a valid, publishable negative.
- Evaluation: a surviving arm fails if its evaluation mean net per trade is ≤ 0 at base cost, or < 50% of its development mean, or it fails at stress cost in both periods.
- Prospective: after 60 sessions of shadow (not paper) running, stop if cumulative net is below −2 SD of the development expectation.
- Any change to windows, roll rule, sizing or costs after seeing a result resets the experiment: new directory, new note, and the examined period is no longer unexamined.

**Robustness checks (declared, not tuned):** ±15 min on each clock (reported, not selected); split by year; split by day of week; with and without the 2020 to 2025 bull years; GC instead of MGC on the same bars (cost model changes, signal does not); MAE/MFE distribution.

**What a shadow run and a paper test would and would not show.** A shadow run (signals logged against IBKR delayed quotes, no orders) proves the clock, calendar and roll logic on live data and gives a real-time fill reference for the two bar opens; it proves nothing about edge. A paper run through the existing execution engine (two market orders a day, one contract) proves the order lifecycle and daily-loss accounting at those clocks and measures realised slippage against the 1-tick assumption. With ~250 trades a year, a true mean of $5/trade and an SD of ~$60 (8-h MGC range at current vol), t = 2 needs ~580 trades, so roughly **two to three years** of paper to confirm; falsification (mean clearly negative) can come in a few months. State that up front.

### 3.3 Contrasting alternative: market intraday momentum on MGC

**Hypothesis:** the return from the prior settlement to 30 minutes before the close predicts the last 30 minutes (Baltussen et al. 2021, mechanism: gamma and rebalancing flows into the close). **Reason it may not:** Gao et al.'s working paper found no intraday momentum in gold; gold options are far less gamma-heavy than SPX; the SPY version is flat since ~2013.

**Frozen rules:** Arm A, legacy close: at the open of the 13:00 ET bar, position = sign(return from prior 13:30 ET settlement to 13:00 ET), exit at the open of the 13:30 ET bar. Arm B, Globex close: at 16:30 ET take sign(return from prior 17:00 ET to 16:30 ET), exit at 16:45 ET bar open (last tradeable bar). 1 MGC, same cost models as §3.2, no filter, no threshold. Benchmark: the regression coefficient's t-stat (the paper's own test) plus the dollar P&L of the sign rule; random-sign control. Same development/evaluation/prospective split and the same failure thresholds. Data identical to §3.2, so the marginal cost of running both is near zero. Falsification is fast (one observation per day) and the two published claims cannot both be right for gold.

### 3.4 Why not keep CRT alongside

Because the one cheap, informative thing left to do with CRT is a **control**, not more trading: run the clock-only arms (always long / always short at 02:00, 06:00, 10:00 ET for 4 h) and a 500-seed random-entry arm with CRT's own stop/target/costs on the existing GC file on the Pi, in a new output directory. If CRT does not beat both controls, the sweep rule added nothing and the file is closed. That needs no new data and about 50 lines in `CrtClock.cpp` (a `--control random|long|short` flag) or a 100-line Python script over `trades.csv` and `bars.csv`. I have not written it; it belongs on the Pi next to the data.

---

## 4. Making the pipeline more robust with free data and tooling (your mid-review request)

Full detail with URLs and unverified items flagged: Appendix E.

**What is actually free and multi-year for CME futures intraday:**

| Route | What you get | Cost | Limits |
| --- | --- | --- | --- |
| **Databento GLBX.MDP3** | Per-contract `ohlcv-1m` (and `ohlcv-1d`, `definition`) for every CME Group instrument from 2010-06; bars open-stamped; empty bars omitted | **$125 one-time credit** for a new account (expires in 6 months); then metered | Continuous symbols (`GC.v.0`) are unadjusted aliases that re-rank daily; build your own roll. The per-GB rate for `ohlcv-1m` is unverified; `metadata.get_cost()` is authoritative and free to call. My estimate: ~$5 per front-month-year, so 15 years of GC+MGC+MCL fits the credit with room to spare, **but confirm before pulling** |
| **Massive (ex-Polygon) Futures Basic** | 1-min aggregates, CME/CBOT/NYMEX/COMEX, 2 years | $0 tier | 5 calls/min; no live/delayed; ticker format and ToS unverified |
| **IBKR paper API** | 15-min TRADES, `useRTH=0`, per expiry, ~2 years post-expiry max | $0 with account | pacing (60 req/10 min hard for ≤30 s bars, soft above), empty responses on throttle; your `ibkr-history` already does this |
| yfinance `GC=F`/`MGC=F` | 15-min last 60 days, 1-min last 7 days | $0 | personal use; volume broken since Nov 2025; vendor front-month stitch |
| FirstRate / MarketParquet samples | 2 weeks GC 1-min; 1 week ES/MES | $0 | validation only |

Dead or not useful: Nasdaq CHRIS (discontinued Aug 2024), Stooq `.F` (blocked), Investing.com (ToS forbids), Tiingo/Alpaca/Finnhub/Twelve Data (no CME futures), Barchart free (daily only), Dukascopy (XAUUSD CFD, not COMEX, no database building).

**Free live or near-live feeds:** the only programmatic, in-terms, zero-cost option is what you already use, IBKR `reqMarketDataType(3)` (10-min delayed for CME). NinjaTrader's free sim feed and dxFeed's demo are delayed and locked to their clients; Tradovate/Rithmic are 14-day trials; tastytrade's real-time DXLink needs a funded account. Real-time COMEX L1 at IBKR is about $10 to $15/month (bundle plus per-exchange L1); that is the cheapest honest upgrade if you ever need it, and it is not required for either §3 candidate.

**Open-source components worth using as oracles, not replacements:**
- `pandas_market_calendars` (MIT): export `CMEGlobex_GC` and `CMEGlobex_CL` schedules to CSV and **diff them against your declared UTC session schedule**. This directly closes the "schedule is an unverified input" gap in §1.3.
- NautilusTrader (LGPL, active, Databento adapter, continuous-futures bars since 1.227.0): replay the same DBN files and compare fills and P&L with your C++ engine on a handful of sessions. Note it stamps bars on close by default (`bars_timestamp_on_close=False` to match yours).
- pysystemtrade (GPL): reference for roll calendars and cost accounting; borrow ideas, not code.
- zipline-reloaded (Apache): independent volume-roll implementation to compare roll dates.
- Lean (Apache): second opinion on Panama/ratio continuous series, but futures mapping needs QC's security master or your own.

**Pipeline changes I would make (described, not implemented; each is a separate small branch):**
1. `scripts/build_session_schedule.py`: generate the UTC session CSV from `pandas_market_calendars`, write sources and SHA-256 into a sidecar, commit the sidecar. Removes the hand-prepared schedule.
2. `scripts/filter_bars_to_schedule.py`: the missing pre-filter step, with counts of dropped bars by reason, so the data operator's manual step is reproducible.
3. `scripts/databento_pull.py`: `get_cost` first, abort above a `--max-usd` (default 0 for credit-only), pull `definition` + `ohlcv-1d` + `ohlcv-1m`, write DBN plus CSV, hash everything.
4. A continuous-series builder with volume roll and 3-day hysteresis, emitting per-month unadjusted bars for fills and a Panama series for signals, plus a roll log.
5. `crt-clock --control {random,long,short}` and a `window-backtest` mode (enter at clock A, exit at clock B) so §3.2 and §3.3 run through the same cost and reporting path as CRT.
6. Commit `trades.csv`, `candles.csv` and `report.md` for every run (they are small); the current gitignore of `results/` is why none of the CRT numbers can be checked today. Keep raw bars ignored.

---

## 5. Other asset classes and strategy forms (your second mid-review request)

Full tables: Appendix D. The agent ran out of search budget before covering micro-futures microstructure and ETF-of-futures proxies, which it flagged; those two rows are my interpretation only.

| Asset / form | Best-evidence strategy | Evidence | Free data | Engine gaps | IBKR paper | Verdict for this program |
| --- | --- | --- | --- | --- | --- | --- |
| **Index options (XSP/SPY)** | Monthly cash-secured put-write / covered call (Cboe PUT, BXM, 30+ yrs; Israelov & Nielsen 2015: mostly equity beta plus volatility premium) | Strong on existence, moderate on usefulness | DoltHub `post-no-preference/options` (2019+, bid/ask, Greeks, no key); OptionsDX SPY/SPX 2010 to 2023 EOD; **IBKR deletes expired options, so no history from the broker** | multi-leg P&L, expiry settlement, assignment; cash-secured avoids margin modelling | yes, monthly cadence tolerates delayed quotes | Good **engine-validation project** (replicate PUT index monthly returns within tolerance); slow as an edge test (12 obs/yr) |
| Short strangles / condors, 0DTE | tastytrade-style rules | Independent replications disagree with vendor claims; peer-reviewed evidence is that retail loses on 0DTE (Beckmeyer et al. 2023; Bogousslavsky & Muravyev 2025) | intraday chains are paid only | margin, intraday MTM, 4 legs | fills fictional on delayed data | Do not bother |
| Tail hedging | long OTM puts | published alpha negative (Israelov 2019) | as above | roll logic | yes | Cost study only |
| **Equities/ETFs** | Overnight-vs-intraday on SPY/QQQ (Lou, Polk & Skouras 2019); turn-of-month (contested post-2001) | Strong pattern; costs and crowding post-2019 unclear | Tiingo free daily; IBKR 15-min | none | yes | Overnight effect is a good second clock-rule test; single-stock cross-sectional work is **survivorship-biased on free data**; PEAD dead for large caps (Martineau 2021); pairs unprofitable after costs post-2002 |
| Dual momentum (GEM) | Antonacci | Replicates in full sample, lagged passive since 2010 (Petit 2026) | free daily | none | trivial | Engine calibration against a known failure, not an edge |
| **FX (IDEALPRO)** | EUR.USD time-of-day (Breedon & Ranaldo 2013; local-hours depreciation; OOS extension 2010 to 2015) | Moderate; post-2015 unknown | IBKR FX bars (entitlement on paper unverified) | none if USD-quote pairs only (no FX conversion in engine) | yes; **under $25k notional is an odd lot, +1 to 2 bps and a $2 minimum** | Viable third clock-rule test; carry/value too slow and compressed post-2008 |
| **Crypto** | BTC time-series momentum | In-sample yes, OOS weak (−255% momentum crash Dec 2020) | exchange public candles (not verified this session) | none (24/7 helps) | 12 to 18 bps per side; SG eligibility unconfirmed; no perps so no funding carry | Research on exchange candles only; not an IBKR paper candidate |
| Micro futures beyond GC | MES/MNQ/MCL/MGC | (not researched; my interpretation) equity micros tightest, MCL 1 tick RTH / 2 overnight per broker sites | Databento credit covers all | roll support needed beyond 2 years | yes | MGC and MES are the right instruments for §3 |
| GLD/IAU as GC proxy | same rules on RTH 15-min | (not researched) | plentiful | none | yes | Only for RTH-only signals; overnight gold is invisible in ETF bars |
| Calendar spreads, Treasuries | | | | multi-leg, rolls | | Blocked by engine; lowest priority |

**Shortlist by research priority across all asset classes:** (1) §3.2 gold session drift on MGC; (2) §3.3 intraday momentum on MGC; (3) overnight-vs-intraday on MES or SPY as a third clock arm; (4) XSP put-write as the options path's validation project; (5) EUR.USD time-of-day once IDEALPRO data entitlement on paper is confirmed.

---

## 5b. Addendum: tests actually run in this session (branch `research/edge-search-2026-12`)

After the review above, free Yahoo data was pulled (no account): `GC=F` hourly, 2024-07 to 2026-12
(13,764 bars, full Globex session, open-stamped; verified by exact aggregation of 15-minute bars)
and `GC=F` daily 2000-08 to 2026-12 (6,589 bars; daily open = 18:00 ET session open, daily close =
settlement). Both are vendor front-month stitches with undocumented rolls; `MGC=F` was discarded
because it sat on a different month for weeks before 2025-08. Rules, split, costs and failure
criteria were committed **before** each run (`docs/research/2026-12-01/EDGE_SEARCH_PREREG*.md`);
everything below is the development stage only, and per the pre-registration **no arm reached
evaluation**. All P&L is per 1 MGC at base cost ($0.96/side + 1 tick + adverse rounding).

| Arm (dev 2024-07-15 to 2025-09-30, 314 trade dates) | n | net $ | mean $ | t | verdict |
| --- | ---: | ---: | ---: | ---: | --- |
| W1 Asia long 18:00→02:00 ET | 294 | −359 | −1.2 | −0.13 | fail (gross +$915; costs $4.33/trade erase it) |
| W2 NY short 08:00→16:00 ET | 291 | −4,066 | −14.0 | −1.11 | fail |
| M1 intraday momentum 13:00→14:00 | 296 | −2,031 | −6.9 | −2.41 | fail (significantly negative) |
| M2 intraday momentum 16:00→close | 292 | −742 | −2.5 | −0.97 | fail |
| **C1 CRT at 1-hour resolution** | 295 | **−8,333** | **−28.2** | **−2.93** | fail; **0.4th percentile of its random-direction control** |
| control: clock-only long at 02/06/10 ET, 4 h | 874 | +3,751 | +4.3 | 0.90 | |
| control: clock-only short, same | 874 | −11,312 | −12.9 | −2.70 | |
| control: buy-and-hold 1 MGC over the stage | | +14,675 | | | |
| T1 12-month trend, daily, 2001-09 to 2015-12 | 172 mo | +11,315 | +65.8/mo | 1.53 | fail (t < 2; predictive t 1.12; always-long +8,364, t 1.13) |

Reading:
- **CRT is now negative on independent data with the project's own definition** (coarser 1-hour entry, labelled as such): it lost on 295 trades, its longs lost $10,235 during a market that rose $14,675 per MGC, and its direction choice was worse than a coin flip (random-direction control median −$2,049, CRT −$8,333). Post hoc, inverting the signal would have made about +$5,800, which matches the public `edge-or-myth-crt` finding and is not a candidate: it was not pre-registered and the controls show it is mostly "be long gold".
- **None of the simple clock rules clears costs at hourly resolution in this window.** W1's gross (+$915 over 294 nights, about $3 per night) is the published Asia-drift sign but below the ~$4.3 round-trip cost, exactly as the 2026 follow-ups reported.
- **12-month trend on gold adds something over always-long but not significantly** on 15 years, and about $1,400 of its $11,315 is estimated roll-gap artefact.
- The hour-of-day table and the 32 exhaustive 8-hour anchors were reported, not selected from; the best single hour (15:00 ET, t = 1.98) and best anchor (03:00 ET long, t = 1.15) are what multiple comparison on 23 and 32 cells produces by chance.

What this changed at the time: the primary candidate (§3.2) became a candidate with a failed first test, with the 15-minute multi-year run as the declared follow-up. That follow-up has now been run.

### 5c. Experiment 3: Databento 15-minute bars, 2010-07 to 2019-12 (development stage)

Data: Databento `GLBX.MDP3` 1-minute bars for every GC/MGC/MCL expiry (batch job
`GLBX-20261201-UH96DLF8BK`, SHA-256 in `results/databento/20261201T084152Z/manifest.json`),
aggregated to 15-minute bars from the highest-volume contract per session (3-session hysteresis
roll calendar), inside the `pandas_market_calendars` `CMEGlobex_GC` schedule, with Databento's 36
degraded dates excluded. GC: 386,238 bars, 4,221 sessions, 4,166 complete. Rules and criteria were
committed before the data arrived (`EDGE_SEARCH_PREREG_3_15MIN.md`).

| Arm (2010-07-01 to 2019-12-31) | n | net | mean | t | verdict |
| --- | ---: | ---: | ---: | ---: | --- |
| **C2: production `crt-clock` binary, 1 GC, $2.50 + 2 bps** | 1,841 | **−$128,495** | −$69.8 | | fail; gross before slippage **−$860** (zero); 18 of 20 periods negative |
| C2 at one tick ($2.51 + 0.25 bps) | 1,847 | −$46,892 | −$25.4 | | fail; 12 of 20 periods negative |
| C2 at stress ($5 + 10 bps) | 1,696 | −$495,140 | −$292 | | fail |
| C1 Python replica, 1 MGC, base | 1,926 | −$7,321 | −$3.8 | −4.47 | fail; 35th percentile of random direction (i.e. no information either way) |
| W1 Asia long 18:00→02:00, 1 MGC | 2,398 | −$1,429 | −$0.6 | −0.52 | fail; best of all 8 h windows (98th pct of random anchors), gross ≈ +$3.7/night, cost $4.3 |
| W2 NY short 08:30→16:45 | 2,342 | −$7,584 | −$3.2 | −1.53 | fail |
| F1 PM-fix short 09:45→10:15 | 2,429 | −$10,356 | −$4.3 | −6.02 | fail; the long control is also −$8,688, so the window is pure cost |
| control: clock-only long / short at 02/06/10 ET, 4 h | 7,157 | −$40,656 / −$15,454 | | | |
| control: buy-and-hold 1 MGC over the stage | | +$2,772 | | | |

July 2014 is missing from the C2 total because the production binary fails closed on one missing
15-minute bar (session 2014-07-31, 88 of 92 bars); the other 11 months of 2014 were run
month by month and are included. **No arm passed; per the pre-registration, nothing proceeds to
the 2020 to 2026 evaluation period, which therefore remains unexamined.**

Conclusion of the gold intraday programme: over ten years and ~1,850 trades, the production CRT
rule has **no gross edge at all** (−$860 before costs on $4M of two-way notional per year), so the
cost debate (2 bps versus 10 bps versus the sampler's quoted spreads) was never the question. The
best clock window in gold earns roughly the round-trip cost of one MGC. Per the declared
follow-up, the gold intraday track is closed; the dataset, roll calendar, schedule generator and
harness are the durable output, and the options and FX tracks in §5 are where the next
pre-registered experiment should go.

### 5d. Experiments 4 and 5: equity-index overnight premium and the published gold intraday-momentum spec

Pre-registered in `EDGE_SEARCH_PREREG_4_OVERNIGHT.md` and `..._5_OVERNIGHT_NOTIONAL.md` (the latter
is a disclosed correction of a sizing error in the former: fixed 100 shares made the cost in bps
swing 6× across 2000 to 2015). Development stages only; nothing passed, so the 2016 to 2026
evaluation period is still untouched for these arms.

| Arm (development) | n | gross | net | net per trade | t | verdict |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| SPY overnight (buy MOC, sell MOO), $50k notional, 2000 to 2015 | 4,025 | ≈ +2.1 bps/night | −$4,126 | −0.20 bps | −0.19 | fail: gross drift ≈ retail round trip (2.3 bps) |
| SPY intraday leg (control) | 4,025 | negative | −$38,045 | −1.91 bps | −1.15 | the published asymmetry is present in gross terms |
| QQQ overnight, $50k | 4,025 | ≈ +2.0 bps | −$5,482 | −0.27 bps | −0.19 | fail |
| GC intraday momentum, Baltussen pit-close spec, 1 MGC, 2010 to 2019 | 2,317 | +$2,578 | −$6,505 | −$2.8 | −6.2 | fail; **OLS t = 6.2**, 99th percentile of random sign: the sign is informative (~0.7 bp per 30 min) and costs are 2.5 bps |

Reading: both families behave exactly as the literature says in gross terms and exactly as the
cost-aware follow-ups say in net terms. The overnight drift (~2 bps a night) and the gold
last-half-hour momentum (~0.7 bp) are real regularities whose size is below a retail round trip.
Switching the overnight arm to MES does not help in the development period (one ES tick was 2.3
bps of notional in 2010); it only becomes marginal at 2020s index levels, which is the evaluation
period and therefore not something to tune on.

**Status of the search.** Five pre-registered experiments, fifteen arms, zero passes. Every arm
with a credible published prior reproduced the published *gross* pattern and none cleared retail
costs. Continuing to run new arms on the same data would now be a search for a false positive; the
batch is closed as declared.

### 5e. Experiment 6: daily SPY Bollinger mean reversion (owner's proposal). First pass on both stages.

Pre-registered in `EDGE_SEARCH_PREREG_6_SPY_MEANREV.md` before the run. Rule: after the close,
20-day mean and population SD of closes; if flat and close < mean − 2 SD, buy at the next official
open; if long and close > mean, sell at the next open; long only, one position, $50,000 per entry in
whole shares. Costs: IBKR Fixed ($0.005/share, $1 min, 1% max), SEC fee on sells, 0.5 c/share
auction slippage (stress 2 c). Dividends credited while held; 13-week T-bill (Yahoo `^IRX`, FRED
was unreachable) on idle cash, reported separately. Data: Yahoo SPY daily, opens unreliable before
1995 so the sample starts there.

| Stage | Trades | Net | Mean / trade | t | Win | Net w/o top 5 | Random-entry control p95 | Exposure-scaled B&H | Exposure | Max MTM DD | CAGR (with T-bill) | B&H CAGR |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Development 1995 to 2012 | 85 | **+$41,970** | $494 | **2.02** | 71% | +$21,345 | $23,864 (actual at 100th pct) | $31,348 | 21.7% | 20.5% | 3.5% (4.6%) | 7.8% |
| Evaluation 2013 to 2026-06 (one run) | 65 | **+$46,140** | $710 | **4.4** | 86% | +$32,393 | $16,213 (100th pct) | $42,738 | 18.4% | 18.8% | 5.0% (5.7%) | 13.7% |
| Stress cost (2 c/share) | | $40,787 / $45,793 | | | | | | | | | | |

All five development criteria and all evaluation criteria pass. Held back: 2026-07 onward.

Trade-level facts (both stages): median hold 9 sessions, 90th percentile 19 to 20, maximum 40; no
forced closes. Worst trades are exactly the declared failure mode: 2008-09-05 → 10-31 (−$11,099),
2002-06 (−$6,385), 2001 (twice), 2020-02-26 → 04-07 (−$6,136). Losing years: 2001, 2002, 2008,
2012 (small), 2020. Worst mark-to-market drawdown $19,048 (Oct 2007 to Oct 2008) in development and
$14,434 (May 2019 to Mar 2020) in evaluation. Mean net per day held $43 (dev) and $74 (eval).

Post-hoc sensitivity (reported only, not used to choose anything; `posthoc_meanrev_sensitivity/grid.csv`):
all 18 cells in lookback {15, 20, 25} × k {1.5, 2.0, 2.5} are net positive in both stages; in
evaluation every cell has t ≥ 2.2 and beats its random control's 95th percentile; the registered
cell (20, 2.0) is third of nine in development, so it was not the best in-sample choice.

What this does and does not establish:
- It establishes that, net of retail auction costs, buying a 2-SD 20-day dip in SPY and selling the
  recovery to the mean beat random timing with the same exposure and beat intermittent beta, in
  both an 18-year development window and a 13.5-year window the project had not examined.
- It does **not** establish an edge over simply holding SPY: at ~20% exposure the rule compounds
  at 3.5 to 5% against 8 to 14% for buy-and-hold. It is a timing overlay that earns ~$500 to $700
  per $50k entry, not a replacement for equity exposure. Its correct comparison is "cash plus this"
  versus "cash", or as a sleeve inside a portfolio.
- The idea has been public since about 2008, so the evaluation window is unexamined by this project
  but not by the world; the fact that it kept working through 2013 to 2026 is the informative part.
- The tail is sampled, not bounded: a longer bear market than 2008 would produce a longer hold and a
  larger loss than −$11k on $50k. There is no stop in the registered rule, by design, and adding one
  now would be tuning.
- Execution: the model assumes MOO fills at the official open. In SPY that is a reasonable
  assumption for $50k; it is still an assumption until measured.

**Against simply holding SPY (`research/edge-search/runs/meanrev_vs_buy_and_hold.md`).** Equity
curves chained across stages (fixed $50k sizing, so strategy P&L is additive while buy-and-hold
compounds with dividends reinvested), T-bill interest while flat, and a static mix with the
strategy's own average exposure (20.3% SPY / 79.7% T-bills, rebalanced daily, cost-free):

| 1995-01 to 2026-06 | Multiple | CAGR | Ann. vol | Sharpe | Max DD |
| --- | ---: | ---: | ---: | ---: | ---: |
| Strategy | 3.38× | 3.95% | 5.7% | 0.28 | 16.3% |
| SPY buy-and-hold | 28.25× | 11.19% | 19.0% | 0.53 | 55.2% |
| Static 20% SPY / 80% T-bills | 7.44× | 6.58% | 8.4% | 0.51 | 21.0% |
| T-bills | 2.15× | 2.46% | | | 0% |

By regime: the strategy loses less than SPY in every bear (dot-com −3% a year vs −22%; GFC −7% vs
−43%; 2022 +1% vs −31%) and lags badly in every bull (2009 to 2019: 2.9% vs 17.2% a year; 2023 to
mid-2026: 5.5% vs 22.9%). Calendar years: beat SPY in 9 of 32, beat cash in 22 of 32. Rolling
5-year windows: beat SPY in 25%, beat cash in 70%, beat the static mix in 25%.

So the honest classification: the entry timing is statistically real (it beats random timing with
identical exposure in both stages, which is the only thing the pre-registered test claimed), but
**as an investment it is dominated**: a constant 20% allocation to SPY has the same average
exposure, a higher return, a higher Sharpe (0.51 vs 0.28) and only a slightly deeper drawdown,
with no trading at all. The strategy's one real property is a shallow drawdown in bear markets
bought at the price of most of the bull market. For someone able to hold SPY through a 55%
drawdown, long-and-hold wins by 8 percentage points a year over 31 years; for someone who cannot,
the static mix is the better instrument. There is no case here for the activity itself.

Next step for this arm, in order (only if the drawdown profile, not the return, is what you want): (1) 60-session shadow log on the paper account comparing IBKR's
MOO/MOC prints with Yahoo's open/close (no strategy orders needed; a 1-share MOO order would do,
with your authorization); (2) if fills match, a paper run of the rule itself at $50k; (3) only then a
discussion of sizing. No change to the rule in the meantime.

### 5f. Round 2: literature pass (unverified) and experiment 7, volatility-managed SPY

The second literature pass (`docs/research/2026-12-01/round2_memory_only/`) was produced after the
session's web-search quota ran out; the notes are from recall with confidence tags and are **not
verified online**. They were used only to pick well-known, repeatedly re-examined rules. The
candidates they surface, in order of evidence quality and feasibility here: (1) volatility-managed
market exposure (Moreira and Muir 2017; Cederburg et al. 2020; Harvey et al. 2018); (2) a
diversified micro-futures trend plus carry portfolio with volatility targeting (Moskowitz, Ooi,
Pedersen 2012; Baz et al. 2015; Koijen et al. 2018), which needs ~$5 of Databento daily data for a
10 to 23 market universe; (3) month-end institutional flow effects in Treasuries and equity index
futures (Etula, Rinne, Suominen, Vaittinen 2020, RFS), multi-day holds where retail costs are
irrelevant; (4) the scheduled-announcement-day premium (Savor and Wilson 2013). Everything intraday
in gold was again judged below retail costs.

**Experiment 7 (pre-registered, `EDGE_SEARCH_PREREG_7_VOLMANAGED_SPY.md`).** Weight on SPY =
min(cap, c / previous month's realized variance), monthly, T-bill cash leg, c fixed on 1993 to 2010
so the uncapped weight averages 1; V1 cap 1.0 (no leverage), V2 cap 1.5 (margin at T-bill + 1.5%).
Benchmark: a static SPY/T-bill mix with the arm's development volatility, frozen.

| Window | Series | CAGR | Vol | Sharpe | Max DD |
| --- | --- | ---: | ---: | ---: | ---: |
| Dev 1993 to 2010 | V1 (cap 1) | 7.30% | 9.8% | **0.43** | 22.8% |
| | equal-vol static mix (w = 0.50) | 5.98% | 9.7% | 0.30 | 31.6% |
| | SPY buy-and-hold | 7.96% | 19.8% | 0.32 | 55.2% |
| Eval 2011 to 2026-06 (one run) | V1 (cap 1) | 9.53% | 10.9% | **0.75** | 17.3% |
| | equal-vol static mix (w = 0.50) | 7.97% | 8.4% | 0.77 | 17.7% |
| | SPY buy-and-hold | 14.10% | 17.1% | 0.77 | 33.7% |
| | V2 (cap 1.5) | 10.55% | 13.9% | 0.68 | 19.3% |

Development reproduces the literature exactly (+0.13 Sharpe at equal volatility, drawdown cut by a
third, all of it from 2008). Evaluation shows **no risk-adjusted gain at all**: Sharpe 0.75 versus
0.77 for both the static mix and plain buy-and-hold; the 2020 spike was too fast for a monthly rule
and 2022 was a slow grind the rule did not avoid. Both arms fail the pre-registered criteria. This
is the Cederburg et al. finding reproduced on your own instrument: the in-sample alpha of
volatility management does not convert into an out-of-sample Sharpe gain for a retail
implementation.

**Running tally after seven pre-registered experiments:** one arm (experiment 6) passed its own
test and is dominated by a static allocation; everything else failed. The literature's own
consensus magnitudes (+0.1 Sharpe for vol management, 2 bps a night for the overnight premium,
sub-bp intraday effects in gold) are being reproduced faithfully; none of them is large enough to
beat holding the index at equal risk once retail costs and out-of-sample decay are applied.

### 5g. Experiments 8 to 11: diversified futures and index-futures clock windows (Databento daily and hourly)

Data: $5.43 of Databento daily bars (all expiries for equity, rates and FX; front-two continuous
for 23 products) and $2.91 of hourly ES/NQ/ZN front-month bars. All pre-registered before running;
development stages only; nothing reached evaluation. Two mechanics defects were found by the
pre-registered diagnostics and corrected with amendments (experiment 8 buffer, experiment 11 N2
window and placebo wording); both run-1 outputs are kept.

| Exp | Arm (development window) | Result | Verdict |
| --- | --- | --- | --- |
| 8 | T1 triple-EWMAC trend, 10 markets, 15% vol target, 2010-07 to 2018-12 | net Sharpe −0.15 (U1), −0.25 (U2); long-only vol-scaled control 0.55; turnover still ~80 RT/market/yr after the fix | fail; the implementation trades too often, and even gross (~+0.4) is below long-only in the 2010s |
| 8 | TC1 trend + carry 50/50 | net Sharpe 0.34 (U1), 0.17 (U2) | fail (< long-only + 0.15) |
| 9 | E1 long ZN L−8 to L−1 (month-end flows) | +10.5 bps/event, t 1.57, 97th pct of random windows; gold placebo −12.7 bps | fail on t; the sign and placebo behave as the paper says |
| 9 | E2 long ES L−1 to L+3 (turn of month) | +13.4 bps/event, t 0.81, 54th pct; the "weak" pre-window is +16.8 bps | fail; no turn-of-month structure in ES 2010 to 2018 |
| 10 | X1 cross-sectional carry within class, 23 markets | Sharpe −0.34; only rates positive | fail |
| 10 | X2 cross-sectional 12-1 momentum | Sharpe −0.32; no class positive | fail |
| 11 | N1 ES long 02:00→03:00 ET | gross t = **5.0** (the only hour past Bonferroni, exactly the published drift); net −$3.14 per MES per trade | fail: ~1.3 bp gross vs ~5 bp round trip at MES size |
| 11 | N2 ES full overnight 16:00→09:00 | gross ≈ +$2.35 per MES per night (~3 bps); net −$2.07 | fail; same arithmetic as SPY overnight in experiments 4 and 5 |
| 11 | N3 NQ 02:00→03:00; N1c conditional | negative net | fail |

Critique of my own implementation, for the record: experiment 8's turnover is still far above the
literature's 2 to 6 round trips per market per year after the buffer fix, so T1's net number should
be read as "this implementation" rather than "trend"; an independently written system
(pysystemtrade) is the right cross-check before concluding anything about trend itself, and the
gross Sharpe of about +0.4 against long-only's 0.55 in a long-only decade is consistent with the
published 2010s drought either way. Experiments 9 to 11 are faithful to their sources and their
development failures are informative: the month-end Treasury window and the 02:00 ET ES hour both
reproduce the published *sign and shape* and both fall short of a retail cost line or a t = 2 bar.

**Loop status after eleven experiments:** the published effects keep reproducing in gross terms and
keep losing to retail costs or to a static allocation. The free-data, known-literature space for a
small futures and ETF account is close to exhausted. The one major, persistent premium not yet
tested here is the equity volatility risk premium via index put-writing (Cboe PUT index, 30+ years
of evidence), which needs option-chain data; the free DoltHub archive (2019 onward) is the next
data source to evaluate.

### 5h. Experiment 12: rolling 4-week SPY put-writing (free DoltHub chains), validation against the Cboe PUT index

Pre-registered (`EDGE_SEARCH_PREREG_12_SPY_PUT_WRITE.md`, with the data amendment to a rolling
4-week cycle because the archive stores only three expirations per snapshot). 94 cycles, 2019-03-16
to 2026-07-17; ATM put sold at the bid, held to expiry, T-bill collateral, $0.75 per contract.

**Validation milestone: failed on the level criterion, passed on co-movement.** Per-cycle
correlation with `^PUT` 0.935 (bar 0.90) but mean absolute difference 0.89 pp per cycle (bar
0.50): the engine earns 0.63% per cycle against PUT's 0.77%. The gap has identifiable structural
causes (SPY puts price dividends where SPX puts do not; bid fills; 4-week weekly-series options
versus monthly; a $0.75 fee), but the pre-registration says a failed milestone stops the
experiment, so no strategy claim is made. Diagnostics only, 2019-03 to 2026-06: put-write CAGR 7.4%
at 13.2% vol (Sharpe over T-bills 0.41, max drawdown 29.6%, worst cycle −29.6% in March 2020)
versus SPY 14.2% at 20.6% (0.62, 31.4%) and an equal-volatility SPY/T-bill mix 10.5% (0.62,
20.1%). In this window put-writing on SPY was dominated by the static mix, consistent with the
Israelov-Nielsen decomposition (mostly equity beta plus a thin volatility premium) and with a
window that contained one crash and a strong bull market. Declared follow-up, not run: a
dividend-adjusted and mid-price variant to isolate the level gap.

### 5i. Experiment 13: Treasury auction price pressure, refunding gains, FOMC windows (official calendars)

Pre-registered (`docs/research/2026-12-03/EDGE_SEARCH_PREREG_13_TREASURY_EVENTS.md`) after locating
the sources through the OpenAlex/arXiv APIs: NY Fed Staff Report 1188 (2026) on auction-day price
pressure, a 2024 SocArXiv preprint on pre-refunding gains, and the 2020/2024 pre-FOMC-drift
follow-ups. Calendars: Treasury Fiscal Data API (1,289 nominal coupon auctions 2010 to 2026, TIPS
and FRNs excluded after a first run that had included 10-year TIPS days; both runs kept) and FOMC
statement dates parsed from the Federal Reserve's own pages (136 scheduled decisions). Hourly ZN
and ES front-month bars; full-size ZN costs ($2.51 + one 1/64 tick per side), MES economics for ES.

| Arm (development 2010-07 to 2018-12) | n | Gross/event | Net/event | t | Event minus baseline t | Random-day pct | Verdict |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| T1 short ZN 09:00→13:00 on 10-year auction days | 102 | +$10.6 | −$25.7 | −1.34 | 1.05 | 81% | fail |
| T2 long ZN 13:00→16:00 on 10-year auction days | 102 | **+$40.3 (~3 bps)** | +$4.0 | 0.20 | **2.15** | **99.3%** | fail on net; the paper's reversal is visible gross |
| T3 both windows, all coupon auctions | 1,196 | +$8.0 | −$28.3 | −4.99 | **2.85** | 100% | fail; same shape, smaller |
| R1 long ZN session before refunding announcement | 34 | +$1.4 | −$34.9 | −0.74 | −0.12 | 45% | fail; no sign of the preprint's effect |
| F1 long ES 14:00 pre-FOMC → 14:00 decision | 68 | +$11.0 | +$6.5 (5.5 bps) | 1.19 | 1.31 | 75% | fail; consistent with the documented decay |
| F2 long ES 14:00→16:00 decision day | 68 | −$4.0 | −$8.4 | −0.85 | −0.43 | 15% | fail |

Reading: the auction-day pattern replicates in sign and in the event-minus-baseline test (the
clock window alone does not explain it), at roughly 3 bps gross for the post-auction reversal and
under 1 bp for the pre-auction leg, against a 2.9 bps retail round trip in ZN. Micro 10-year yield
futures would cut the cost by about a quarter, not by the factor of five needed. The ES placebo is
negative on the same clocks, so it is a Treasury effect, not a time-of-day artefact. Nothing goes
to evaluation. This is the cleanest "real but un-harvestable at retail cost" result of the series.

### 5j. Experiment 14: short-dated (~2-week) out-of-the-money SPY put-writing. First arm to pass both stages, with a caveat that matters

Pre-registered (`docs/research/2026-12-03/EDGE_SEARCH_PREREG_14_SHORT_OTM_PUTS.md`) from a 2026
Knowledge-Based Systems paper on SPXW put-writing (ultra-short, far-OTM best). Data: the 94
experiment-12 snapshots, each with the stored ~14-day expiration (DoltHub), strikes at about 4%
below spot for both the "5%" and "3%" arms because the archive's strike grid is coarse (median
K/S 0.959 and 0.962). One SPY put sold at the bid, held to expiry, cash-settled, T-bill collateral,
$0.75 per contract; **a put is held on only 53% of trading days** (2-week option every 4 weeks).

| Arm | Stage | Cycles | CAGR | Vol | Sharpe over T-bills | Max DD (expiry accounting) | Worst cycle | SPY same spans (CAGR / Sharpe / DD) | Equal-vol mix (CAGR / Sharpe / DD) |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | --- | --- |
| S1 ~5% OTM | Dev 2019-03 to 2022-12 | 49 | 3.8% | 4.6% | **0.71** | 6.7% | −6.7% (Feb 2020) | 6.7% / 0.52 / 15.5% | 2.9% / 0.52 / 5.0% |
| S1 | Eval 2023-01 to 2026-06 (one run) | 45 | 4.7% | 0.4% | 5.19 | 0.0% | +0.2% | 9.4% / 0.72 / 10.0% | 2.6% / 0.72 / 0.1% |
| S2 ~3% OTM | Dev | 49 | 5.4% | 5.6% | **0.88** | 6.7% | −6.7% | 6.7% / 0.52 / 15.5% | 3.3% / 0.52 / 6.2% |
| S2 | Eval (one run) | 45 | 5.6% | 1.9% | 1.72 | 2.5% | −2.5% | 9.4% / 0.72 / 10.0% | 3.7% / 0.72 / 1.5% |

Both arms pass every pre-registered criterion in both stages (stress costs change Sharpe by
under 0.05). **That is the honest headline, and it is not yet a result**, for three reasons that
the pre-registration itself anticipated and that the diagnostics make concrete:

1. **Expiry-only accounting hides the mark-to-market.** The evaluation's zero losing cycles are a
   property of the sampling grid: the 2025-03-28 → 04-11 cycle (K = 533) settled with SPY at
   533.94 after SPY had closed at 496 on 04-08; the intra-cycle intrinsic loss was **−6.7% of
   collateral on a close basis and −9.4% on a low basis** while the booked result was +0.34%. The
   same cycle is the worst in development's accounting terms (Feb 2020: −6.7% realised, −10.5% on
   lows). A cash-secured writer survives these, but any account measured on equity does not see a
   0.4% volatility.
2. **Coverage is half the calendar**, and the two largest 2023 to 2026 drawdowns fell partly or
   wholly between held cycles (Aug 2024 began three days after a cycle expired; the April 2025
   crash was caught only by its last day). Over 2019 to 2026, 7.4% of all 10-trading-day windows
   lost more than 4%; the design samples about half of them.
3. The dev and eval periods contain exactly one crash each; the premium harvested in between is
   real (the VRP literature's prior) but the payoff distribution is dominated by the tails.

Declared follow-up, running now: a **true continuous 2-week roll** (about 190 cycles, no gaps)
with the same strikes and costs, plus the intra-cycle MTM lower bound reported alongside expiry
results. If that passes the same criteria on both stages with MTM drawdown below SPY's, this
becomes the first candidate in the series worth a prospective shadow log (XSP, one contract,
cash-secured). It is still not an edge over holding SPY on return; it is a volatility-premium
sleeve with a documented crash profile.

## 6. One concrete next action

**Create a Databento account, run `metadata.get_cost(dataset="GLBX.MDP3", schema="ohlcv-1m", stype_in="parent", symbols=["GC.FUT","MGC.FUT","MCL.FUT"], start="2010-06-06", end=<today>)`, and report the quoted dollar figure.** This spends nothing. If the quote (plus `ohlcv-1d` and `definition`) fits inside the $125 credit, pull it, hash it, and freeze it as the project's reference dataset. I am not doing this for you because it requires an account in your name and I was told not to acquire data without asking.

Why this and not a strategy step: every item above, including the CRT controls' holdout, both §3 candidates, the roll builder and the calendar diff, is blocked on a multi-year full-session dataset that the IBKR paper account cannot produce. It is the single step that unblocks everything else, and it is the only free one.

Independently and immediately, on the Pi where the data lives: run the clock-only and random-entry controls against the existing CRT run (§3.4). That costs nothing and will most likely close the CRT question for good.

---

## Appendices (verbatim research outputs, in `docs/research/2026-12-01/`)

- A. `crt_evidence.md`: CRT origin, public tests, gold intraday literature, mean-reversion vs persistence evidence.
- B. `forums_fees.md`: practitioner ideas, IBKR/CME/NFA fees, margins, spreads, delayed-data facts, baselines, red flags.
- C. `established_families.md`: intraday momentum, trend, ORB, overnight drift, carry/vol-target/TOM, decay meta-studies.
- D. `other_assets.md`: options, equities/ETFs, FX, crypto, micro futures, viability tables and do-not-bother list.
- E. `free_data_tools.md`: free data sources, live feeds, open-source frameworks, recipes, pitfalls.

## Protections observed

No broker order was submitted, cancelled or modified. Automated trading was not enabled. The sampler was not touched (it does not run on this machine). The shared `main` branch and every remote branch are unchanged. Inspection used a detached worktree; this report and the appendices are committed on a new local branch only (not pushed). No data was purchased and no subscription changed. No existing research output was overwritten.
