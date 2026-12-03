# Edge search, experiment 13 (Treasury auction price pressure, refunding-announcement gains, FOMC windows), pre-registration

Date: 2026-12-03, written before any run. Script: `scripts/edge_search_events.py`.
Sources were located and their abstracts read through the OpenAlex and arXiv APIs in this session
(full texts not read; magnitudes below are therefore not quoted from the papers).

## Basis

- **Treasury auction-day price pressure.** Federal Reserve Bank of New York Staff Report 1188
  (2026, "Intraday Price Pressure and Order Flow Around U.S. Treasury Auctions",
  https://doi.org/10.59576/sr.1188): with 33 years of intraday data, yields rise in the hours
  before an auction and reverse afterward; the pressure is tied to dealer risk-bearing constraints
  and transmitted by order flow; it has not increased in recent years. Mechanism-based,
  mechanically timed (auctions close at 13:00 ET), and testable here with ZN hourly front-month
  bars 2010 to 2026 and the official auction calendar (TreasuryDirect API, downloaded 2026-12-03,
  `results/edge-search/calendars_events/treasury_coupon_auctions.csv`).
- **Pre-refunding-announcement gains.** SocArXiv preprint (2024/2025, "Pre-Refunding Announcement
  Gains in U.S. Treasurys", https://doi.org/10.31235/osf.io/xucf8_v2): substantial and intensifying
  positive returns in medium- and long-term Treasuries on the day before the quarterly Treasury
  Refunding Announcement, attributed to resolution of fiscal uncertainty; stronger right after an
  FOMC meeting. Four events a year.
- **FOMC windows.** Lucca and Moench (2015) pre-announcement drift; "The disappearing pre-FOMC
  announcement drift" (Finance Research Letters 2020, https://doi.org/10.1016/j.frl.2020.101781)
  and a 2024 Applied Economics study finding the drift present but short-lived around
  press-conference meetings. Included as a replication with a decayed prior, using decision dates
  parsed from the Federal Reserve's own calendar pages
  (`results/edge-search/calendars_events/fomc_decision_days.csv`).

## Data

Databento hourly front-month `ZN.v.0` and `ES.v.0` (experiment 11 files, hashes recorded there).
Hourly bars cannot place 13:00 ET exactly between bars; the 13:00 bar open is the auction-close
proxy (auction results print at about 13:02). ZN economics: full-size, $1,000 per point, tick
1/64 = $15.625; costs $2.51 + one tick per side (stress three ticks). ES via MES economics as
in experiment 11.

## Arms (frozen; ET bar-start clocks; entries and exits at bar opens)

- **T1 pre-auction short:** on every 10-year note auction day (new issue and reopening), short ZN
  from the 09:00 open to the 13:00 open.
- **T2 post-auction long:** long ZN from the 13:00 open to the 16:00 open on the same days.
- **T3 all coupon auctions:** T1 and T2 applied to every 2-, 3-, 5-, 7-, 10-, 20- and 30-year
  auction day (one position at a time; if two auctions fall on one day it is one event).
- **R1 pre-refunding long:** long ZN from the 09:00 open to the 16:00 open on the session before
  each refunding announcement; announcement day = the first Wednesday of February, May, August and
  November (our rule for the calendar, labelled an assumption; verified against Treasury press
  dates for 2021 to 2023 from memory only).
- **F1 pre-FOMC (replication):** long ES from the 14:00 open on the day before a decision day to
  the 14:00 open on the decision day. **F2 post-FOMC:** long ES from the 14:00 open to the 16:00
  open on the decision day.
- Controls: the same clock windows on all non-event days (baseline mean and the event-minus-
  baseline difference with its t); a random-day control matching each arm's event count (500
  draws); for T1/T2 the same windows on ES (placebo).

## Stages

Development 2010-07-01 to 2018-12-31; evaluation 2019-01-01 to 2026-06-30, run once per surviving
arm; 2026-07 onward held back. Note: the NY Fed sample covers both stages; "out of sample" here
means out of this project's sample and after the papers' publication only for 2024 to 2026.

## Failure criteria (decided now)

Development: an arm fails if mean net per event ≤ 0; or t < 2.0; or the event-minus-baseline
difference has t < 2.0 (the clock window alone explains it); or net without the 5 best events ≤
0; or it does not exceed the random-day control's 95th percentile. Evaluation: fails if mean net
≤ 0, or < 50% of the development mean, or stress-cost net ≤ 0 in both stages.

## What this cannot show

Event counts are modest (about 100 ten-year auctions per stage, 34 refunding days, about 68 FOMC
days), so only effects of several bps per event are detectable. Hourly bars blur the exact
auction minute; a pass is a reason to re-run at 1-minute resolution and to shadow-log, not a
tradeable result.
