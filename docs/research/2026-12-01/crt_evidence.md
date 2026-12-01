# Research report: Candle Range Theory (CRT) on COMEX gold, context and evidence

**Access caveat (important).** Direct page fetching (curl) was blocked in this sandbox, so every item below was obtained through web-search result extracts rather than by reading full pages. Where I quote "what the source claims", it is as relayed in those extracts. I did not fabricate anything, but I also could not verify tables, footnotes or methodology sections beyond what the extracts exposed. Items I could not access at all are marked as such.

---

## 1. Origin and definition of "Candle Range Theory"

**Who, when.** The name and framing are consistently credited to the X/Twitter trader **Romeotpt ("Raid")**, with **Sham (@SpeculatorFL)** as the main early secondary source.

- Sham's "CRT: Candle Ranges Theory" thread, X, **28 April 2024** (26 tweets, ~550k views). *Claims:* "There's considerable debate about the true authorship of CRT, yet the answer is unequivocal: it is @Romeotpt." Core premise: "Every single candle is a range" with its own high/low (liquidity) and its own Power-of-3 (accumulation, manipulation, distribution). Romeotpt replied the same day: "Not everything; but excellent thread." Two earlier Sham posts (18 April 2024) introduced the same idea. *My interpretation:* the earliest datable public formalisation I found is April 2024; nothing surfaced suggesting a written canonical rulebook from Romeo himself, and FlameseN's derivative thread (13 May 2024) states Romeo "has yet to unveil the full extent" publicly.
- crtterminal.com "Who created CRT" (undated, vendor) and LuxAlgo's library page (undated) both say CRT is derived from ICT concepts (liquidity sweep, Power of Three, session high/low liquidity) and was popularised around 2024. LuxAlgo adds: "no independent, published study tests it, and most claims about it online are anecdotal." ICT-aligned sources call it a relabel of what ICT already taught.

**Canonical mechanical skeleton (consensus across fxnx, proea, quantum-algo, tradingwyckoff, eltraderfinanciado, all undated vendor/blog pages):**
1. Candle 1 (C1) defines a range (high, low, midpoint = "equilibrium").
2. Candle 2 (C2) wicks beyond exactly one side of C1 and **closes back inside** C1's range. An inside bar is not a CRT; a candle that sweeps both sides is excluded or treated as a "double purge". A C2 *close* beyond C1 is a breakout, not a CRT.
3. Candle 3 (C3) is expected to expand toward the opposite side. Stop beyond C2's wick extreme; targets: C1 midpoint (partial) and opposite C1 extreme (full).
4. Entry is usually on a lower timeframe (15m or 5m) rather than waiting for the 4H close.

**Discretionary layer (where the community, not the skeleton, decides):**
- Which candles "count": Sham's "selection protocols" prefer inside-bar C1s, candles near "PD arrays", and candles formed at specific "Times". fxnx (undated) says the 4H opens that matter are **01:00, 05:00, 09:00, 13:00 New York**, i.e. the candles bracketing London and NY. *My interpretation:* this is a different 4H grid from the hobbyist's 18:00/22:00/02:00/06:00/10:00 ET grid, so the candidate is already a variant of the folklore, not a replication of it.
- Direction bias from the higher timeframe ("CRT says nothing about direction on its own", fxnx).
- Entry confirmation (MSS/CISD, FVG, "turtle soup" on the lower timeframe), killzones, and Sham's "TSQ" sequence. Vendors openly state there is "no single audited CRT win rate" and that it is "a discretionary framework, not a mechanical system" (crttrading.com, undated).
- Some guides allow the sweep and the close-back-inside to occur on different candles (quantum-algo), which contradicts the strict version.

---

## 2. Public quantitative tests of CRT and related sweep-and-reclaim setups

| Source | Setup / market / period | Stated result | Costs | Trade log published? | Flags |
|---|---|---|---|---|---|
| **ProEA, "Fractal Model, what we measured"** (undated, ~2026) | CRT skeleton + CISD, 108 versions (3 TF pairs x 3 entries x 3 targets x 4 filters), 7 markets incl. gold, FX, NQ, ES, BTC, Jan 2018 to Sep 2026; rules SHA-256 fingerprinted before first run; dev 2018-22, check 2023-24, final 2025-26 | Before costs "a coin flip"; 9/108 positive after costs in-sample, best +0.032R/trade; the 3 best in-sample versions lost in 2023-24. 5m textbook version: -0.004R/trade before costs over 83,460 trades, then ~-0.16R/trade from costs. One gold daily-candle version passed 2023-24 (46 trades, +0.104R) then went -0.022R/trade, PF 0.96, over 50 trades in 2025-26 | Gold $0.40 RT, NQ 2.0 pts, ES 0.6, FX 1.0-1.4 pips; stressed 1.5x | Per-version tables described; I could not confirm raw trade CSVs | Vendor site, but pre-registration and holdout design are above the norm; the random-entry control found a real but tiny effect (<0.01R, p=0.01) |
| **GitHub mathematation860-boop/edge-or-myth-crt** (~Sep/Oct 2026) | "Classic CRT" per Smart Risk YouTube, XAUUSD Dukascopy 1-min bid/ask, 1 Jan 2020 to 18 Sep 2026; 1H NY 08:00 range; also hour-by-hour | Classic CRT: 563 trades, 44.8% WR, -0.061R/trade, PF 0.89, 47R max DD. **All 22 trading hours negative.** Inverted "Failed CRT" (trade the 4H breakout) was the best of 32 variants: +0.05R/trade, longs +0.108R, shorts -0.011R, "most of the edge came from gold's uptrend" | Real bid/ask + $0.05 slippage; spread sensitivity 0 / $0.20 / $0.60 | Yes, gzipped CSVs for every trade, code (crt.py) | Author flags the hero variant as best-of-32 and "a candidate to forward-test, not proof" |
| **TradingView study** cited by eltraderfinanciado.com (undated) | Raw CRT, gold 2009-2019 and EURUSD 2000-2021, 1m to daily | Opposite extreme reached before stop in 42.8% to 49.0% of cases; multi-TF confluence lowered hit rate to 28-32.5%; 9-EMA trend filter +2.9 to +6.6 pts while discarding 60-65% of trades; 86-92% of setups resolve within 3 candles | Not stated | Not stated | **Could not locate the original publication**; secondary only, no external review |
| **ripbacktest.com, Liquidity Sweep Reversal NQ** (undated) | 5m close back inside after sweeping a recent high/low, stop 2 ticks beyond, no target, 1-min NQ; designed 2020-2026 (6 variants seen), frozen, then run once on 2010-2019 OOS | 3,179 trades, +$3.18/trade after costs, PF 1.02, WR 21.7%, DD -$27,593; negative without 10 best trades; beat 500 random-entry controls by about the size of costs; London hours lost (PF 0.86), night 16:01-03:00 best (PF 1.27) | $15.76 RT | Period/year tables described; raw log not confirmed | Honest OOS design; verdict "Buried, fragile" |
| **arXiv 2610.35887, Veer Taylor** (SSRN 15 Jul 2026; arXiv Sep 2026) | ICT AMD/PO3 on NQ, 15-min data, 4 years, N=484 signal days | Signal fires 44% of days; 57% of valid signals hit target before the 9:40 entry window; "no directional information beyond the daily trend regime"; strict backtest produced only 6 trades | $3 + 1.5 pts/side secondary scenario | Code: github.com/veertaylor19/amd-backtest | Tiny tradeable sample; single-author preprint |
| **MQL5 blog, "PO3 and Judas swing tested on 18 years of gold"** (31 Oct 2026) | XAUUSD hourly Dukascopy 2008-2026, 4,844 days, NY time | London breaks Asian range then NY reverses: 48.9% of 2,026 up-breaks, 50.0% of 1,761 down-breaks; Judas swing 50.0% of 4,841 days; **when London broke the Asian range the move continued on 54% of days**; mean predicted-direction moves +0.02%, -0.03%, -0.03% | None (frequency study) | No | Author sells an MT5 product; but this is a conditional-frequency count, not a tuned system |
| **arXiv 2605.04004, Mathias Mesfin** (May 2026, v3 Sep 2026) | 14 OHLCV signal families on MNQ 5-min, 947 days 2021-2025, walk-forward; includes "Asia liquidity grab" (price pierces 20:00-02:00 ET session extreme then closes back inside) and an MGC (micro gold) OU mean-reversion test over 1,091 days | Asia grab: 6,442 events; fading it -2.20 pts/trade (T=-14.1), continuation -1.80 (T=-13.2); gross directional content 0.2-0.8 pts, below friction either way. MGC OU: all configs negative at 0.50-pt friction; 60-min half-life ~8 hours. ORB pullback entries: 80.7% stop-out rate | MNQ 2.0 pts; MGC 0.50 pts (corrected from v1) | Not stated | Independent researcher; reviewer notes cost gates unverified |
| **dev.to / moonthetrain, "79 setups on ES and NQ"** (~Nov 2026) | ICT 2022 model, Silver Bullet, London, Dukascopy 1-min CFDs 2014-2026 | Best PF 0.96; with zero costs 5 of 6 runs still below break-even; 2R setups won 26-41% | From data spread | Code: github.com/truongxxxx/ict-backtest | CFD data, not futures |
| **mathematation860-boop/edge-or-myth-liquidity-sweep** (2026) | 5m sweep + break of sweep candle, Gold + Nasdaq, Oct 2025 to Sep 2026 | Gold 350 trades 39% WR PF 1.67 (with 4H trend filter); NQ 176 trades PF 1.43; unfiltered NQ PF 0.97 | Stated as real spread | Yes, CSVs | One year only; "fixed" variants chosen after seeing originals |
| **Turtle Soup (Connors/Raschke 1995)** via ripbacktest ES 16-year test (undated) and MQL5 article 2717 | Daily 20-day failed-breakout rule | ES: "No proven edge, 4 variants tried, 0 passed"; a "42 futures" study gives original Turtle Soup a "D" (cited secondhand) | ES costs not exposed in extract | No | Raschke/Connors themselves warned against purely mechanical use |
| **Botsfolio liquidity-sweep study** (undated, crypto) | BTC 4H/6H/daily sweeps, 181 setups | 45% positive-R on 4H, -0.24R/trade after fees | Fees included | No | Crypto, small N |

**Vendor claims to discount:** tradingwyckoff.com ("PF > 1.5 over 20+ years", no method), crttrading.com ("~45% raw, ~70% with killzone + MSS", self-described as "illustrative, not audited"), a course blog claiming 80% win rate, a Scribd PDF claiming 55-70%. None publish trade logs.

**Forums:** No CRT backtest thread surfaced on futures.io, Elite Trader, Forex Factory or r/algotrading in my searches. Quantpedia and QuantifiedStrategies have no CRT or Turtle Soup test that I could find (QuantifiedStrategies covers the trend-following Turtle system and a gold overnight GLD note only).

**Common flags across the positive-sounding results:** best-of-N variant selection after the fact (edge-or-myth Failed CRT: 1 of 32; ripbacktest: 1 of 6; ProEA: 1 of 108), reliance on gold's 2020-2026 uptrend for long-side edge, tiny per-trade edges (0.01 to 0.1R) that costs erase, and no raw logs for the vendor claims.

---

## 3. Gold intraday / time-of-day evidence relevant to 02:00, 06:00, 10:00 ET entries

- **Caminschi & Heaney (2014), JFM 34(11):1003-1039, "Fixing a Leaky Fixing".** *Claims:* GC and GLD 2007-2011; elevated volume and volatility immediately after the PM fixing *starts* (10:00 ET), significant return advantages in the first 4 minutes, early-fix trades predict fix direction in some cases >90%, no significant effect after publication. *Persistence:* sample ends before the March 2015 switch to the LBMA/IBA auction. Aspris, Foley, O'Neill (JFM 2020, "Benchmarks in the spotlight") and their earlier working papers report information leakage under the old fix and tighter spreads and shorter fixes after reform; Crain, Hoelscher & Jones (2020, "Fixing the Fix") find no meaningful return differences but structural volatility changes post-reform. Speck's post-reform chart (acting-man, 2015) claims the average decline moved from the PM to the AM fix. *My interpretation:* a 10:00 ET volatility/volume burst is well documented for the 2007-2011 era and coincides exactly with the hobbyist's 10:00 ET candle open; whether a directional drift survives post-2015 is not established in anything I could read.
- **Iwatsubo, Watkins & Xu (2018), J. Commodity Markets** (1-min data Sep 2014 to Mar 2015, TOCOM and COMEX gold/platinum). *Claims:* volatility L-shaped in Tokyo hours, U-shaped in London hours, declining through New York; peaks at Tokyo, London and NY opens; uninformed trading dominates Tokyo, informed trading dominates NY. *Interpretation:* the 02:00 ET candle (London pre-open) and 06:00 ET candle sit in the lowest-volatility part of the 24h cycle for a 4H range to form, and the 10:00 ET candle opens into the most informed session. Short sample (7 months).
- **Elder, Miao & Ramchander (2012), JBF 36(1):51-65** (2002-2008 intraday). *Claims:* 08:30 ET US releases (NFP, durable goods) have the largest and fastest effect on gold return/volatility/volume; adjusted R2 ~35% of gold volatility at 08:30; 10:00 ET announcements raise volatility by about half as much. Christie-David et al. (2000, 1992-1995) found only 4 of 23 releases significant. *Interpretation:* a 06:00-10:00 ET C2 candle routinely contains 08:20 COMEX pit open, 08:30 data and sometimes 10:00 data; sweeps in that window are often information-driven, which is the regime where fading is least supported.
- **Blose, Gondhalekar & Kort (2017/2018), J. Econ. & Finance 42(3):526-549.** *Claims:* COMEX front-month gold overnight returns significantly positive, day returns significantly negative, 1985-2012, present in up and down markets, "economically important even with transaction costs". *Persistence:* yuratrading.com (8 Jul 2026, tick data 2019-2021, 774 nights) measured PM-fix-to-AM-fix drift at +$0.90/oz/night, 54.5% up, decaying to $0.002/night in 2021, and all 36 cost-inclusive CFD variants lost; ripbacktest's 22-year hour-by-hour XAUUSD study: "Gold rose at night. Mostly because the night is long." QuantifiedStrategies' GLD note: average overnight gain 0.04%, "not tradable". Donati & Jung (CBS thesis, 15 May 2019) find a "hat-shaped" pattern (appreciation in eastern hours, depreciation thereafter), with fix-time drops in the alleged-manipulation years.
- **Hauptfleisch, Putniņš & Lucey (2016), JFM 36(6):564-586** (1-sec midquotes 1997-2014). *Claims:* COMEX leads London in price discovery on all metrics; before 2006 shares followed daylight hours, after Globex intraday variation "greatly diminishes"; weak evidence the fix raises London's share; US GDP/PPI raise COMEX's share, NFP raises noise.

---

## 4. Mean reversion after range-boundary breaks at multi-hour horizons in futures

**Evidence for reversal (mostly index/currency futures, opening-gap framing):**
- Grant, Wolf & Yu (2005), JBF 29(5):1311-1327: S&P 500 futures Nov 1987 to Sep 2002, significant reversal in the first 30-60 minutes after large opening moves, stronger after large up-opens.
- Fung, Mok & Lam (2000), JBF 24:1179-1201: S&P (Sep 1993 to Jun 1996) and HSI futures, reversal size scales with opening move and "can be exploited after transaction costs". A CME currency-futures study (1988-2003) finds reversals in 5 of 7 contracts.
- Mesfin (arXiv 2605.04004): MNQ ORB pullback entries stopped out 80.7% of the time, which he reads as "predominantly identifying reversals of breakout attempts". Gold-specific: MGC 60-min OU half-life ~8 hours, but all configurations lost after 0.50-pt friction.
- Ready & Ready (2019 working paper): for oil, gold and copper, order-flow and news price impacts are "mostly permanent at seven-minute horizons", "essentially no reversal or continued trend".

**Evidence for persistence (counter-evidence):**
- MQL5 18-year gold study: London breaks of the Asian range continued on 54% of days.
- Baltussen, Da, Lammers & Martens (2021), JFE 142(1):377-403, 60+ futures 1974-2020 incl. 5 metals: rest-of-day return predicts last-30-minute return; commodity sleeve Sharpe 1.42, 56% hit rate, weaker OOS for commodities (40-50% of contracts significant). Gold-specific coefficients are in appendix Table B3, which I could not open.
- Chinese gold/silver futures (Global Finance Journal 2025; Zhou working paper): both intraday reversal and later-session momentum exist, with predictive half-hours shifting after night trading was introduced; not directly transferable to COMEX.
- edge-or-myth-crt: the inverted "Failed CRT" (trade the 4H close beyond the range) beat the fade in every split tested on XAUUSD 2020-2026.

**Net reading (my interpretation):** academic reversal evidence is concentrated at sub-hour horizons after *opening gaps*, not at 4-hour horizons after intra-session range sweeps. At multi-hour horizons in gold the public evidence leans toward neutrality or mild continuation, and no accessible study supports a tradable fade of 4H-range sweeps net of costs.

---

## Sources

1. Sham (@SpeculatorFL), "CRT: Candle Ranges Theory" X thread, 28 Apr 2024: https://twitter.com/SpeculatorFL/status/1784493604473618604 (unroll: https://en.rattibha.com/thread/1784493604473618604)
2. FlameseN, derivative CRT thread, 13 May 2024: https://en.rattibha.com/thread/1790141530461622525
3. crtterminal.com, "Who Created CRT?", undated, vendor: https://crtterminal.com/learn/who-created-crt
4. LuxAlgo library, "Candle Range Theory", undated: https://www.luxalgo.com/library/concept/candle-range-theory/
5. fxnx.com, CRT explainer (01:00/05:00/09:00/13:00 NY grid), undated: https://fxnx.com/en/blog/candle-range-theory-crt-explained-sweep-close-back-inside
6. ProEA, "Fractal Model: 108 versions, 7 markets", undated: https://proea.app/en/blog/fractal-model-what-we-measured and CRT page https://proea.app/en/blog/candle-range-theory
7. GitHub, mathematation860-boop/edge-or-myth-crt, 2026: https://github.com/mathematation860-boop/edge-or-myth-crt
8. GitHub, mathematation860-boop/edge-or-myth-liquidity-sweep, 2026: https://github.com/mathematation860-boop/edge-or-myth-liquidity-sweep
9. eltraderfinanciado.com, "CRT Trading: Candle Range Theory and Turtle Soup", undated (cites unlocated TradingView study): https://www.eltraderfinanciado.com/en/blog/crt-trading
10. ripbacktest.com, "Liquidity Sweep Reversal Strategy: NQ 2010-2019", undated: https://ripbacktest.com/posts/liquidity-sweep-reversal-strategy-nq/ (index incl. ES Turtle Soup and XAUUSD hour-by-hour: https://ripbacktest.com/)
11. Veer Taylor, arXiv 2610.35887 / SSRN 7150238, 2026: https://arxiv.org/abs/2610.35887
12. MQL5 Traders' Blog, "ICT Power of Three and the Judas swing, tested on 18 years of gold", 31 Oct 2026: https://www.mql5.com/en/blogs/post/778873
13. Mathias Mesfin, arXiv 2605.04004 (v3 Sep 2026): https://arxiv.org/abs/2605.04004
14. moonthetrain, dev.to, "ICT Trading Strategy Backtest: 79 Setups on ES and NQ", ~Nov 2026: https://dev.to/moonthetrain/ict-trading-strategy-backtest-79-setups-on-es-and-nq-d4o
15. MQL5 article 2717, Turtle Soup / Plus One test (gold, oil, USDJPY): https://www.mql5.com/en/articles/2717
16. Botsfolio, "Liquidity Sweep (Stop Hunt)", undated: https://botsfolio.com/learn/liquidity-sweep
17. Caminschi & Heaney (2014), JFM: https://onlinelibrary.wiley.com/doi/abs/10.1002/fut.21636
18. Aspris, Foley, Gratton & O'Neill, "Towards a New Fix" (working paper) https://acfr.aut.ac.nz/__data/assets/pdf_file/0011/29792/A-Aspris-Towards-a-New-Fix-Version-005-Submit.pdf ; published as Aspris, Foley & O'Neill (2020) JFM 40(11)
19. Crain, Hoelscher & Jones (2020), "Fixing the Fix for Silver and Gold": https://bearworks.missouristate.edu/cgi/viewcontent.cgi?article=1565&context=articles-cob
20. Iwatsubo, Watkins & Xu (2018), J. Commodity Markets (RIETI DP PDF): https://www.rieti.go.jp/jp/publications/dp/17e120.pdf
21. Elder, Miao & Ramchander (2012), JBF (open PDF): https://mountainscholar.org/items/e073c497-6566-4d5b-8e13-b08f1ede2236/full
22. Christie-David, Chaudhry & Koch (2000), J. Econ. & Business: https://www.sciencedirect.com/science/article/abs/pii/S0148619500000291
23. Blose, Gondhalekar & Kort (2017/18), J. Econ. & Finance: https://link.springer.com/article/10.1007/s12197-017-9403-0
24. yuratrading.com, "Gold Overnight Drift Backtest", 8 Jul 2026: https://yuratrading.com/blogs/gold-overnight-bias
25. Donati & Jung, CBS thesis, 15 May 2019: https://research.cbs.dk/files/59803241/651553_Thesis_Contract_13383.pdf
26. Hauptfleisch, Putniņš & Lucey (2016), JFM (open PDF): https://opus.lib.uts.edu.au/bitstream/10453/41414/4/GoldILS%20JFutMkt%20Forthcoming.pdf
27. Baltussen, Da, Lammers & Martens (2021), JFE (open PDF): https://academicweb.nd.edu/~zda/intramom.pdf
28. Grant, Wolf & Yu (2005), JBF: https://digitalcommons.montclair.edu/acctg-finance-facpubs/70/
29. Fung, Mok & Lam (2000), JBF: https://scispace.com/pdf/intraday-price-reversals-for-index-futures-in-the-us-and-137ieyy6y7.pdf
30. Speck, post-2015 fix pattern (acting-man, 2015): https://acting-man.com/?p=41532 ; Speck, Gold-Eagle seasonal intraday chart: https://www.gold-eagle.com/article/price-anomalies-gold-market

Not accessed / not found: the original TradingView CRT study behind the 42.8-49.0% figure; any Quantpedia or QuantifiedStrategies CRT test; any futures.io, Elite Trader, Forex Factory or r/algotrading CRT backtest thread; Romeotpt's own primary rule set.

---

## What this means for the GC CRT candidate

Nothing I found supports treating 39 trades as evidence of an edge. Every large, cost-aware public test of the same skeleton (ProEA 108 variants on seven markets incl. gold; edge-or-myth 563 XAUUSD trades with all 22 hours negative; ripbacktest 3,179 NQ sweeps at PF 1.02) lands at or below break-even after costs, and the one gold study with an 18-year sample finds range breaks continue slightly more often than they reverse. The sign flip between 2 bps and 10 bps slippage mirrors ProEA's and ripbacktest's finding that costs are the whole story. The 06:00 and 10:00 ET candles overlap the 08:30 ET news window and the PM-fix burst, both documented as information-driven volatility, which is the regime least favourable to fading. Prior CRT variants on the same data losing money is itself a multiple-testing warning. At best this is a hypothesis for a frozen, out-of-sample forward test.