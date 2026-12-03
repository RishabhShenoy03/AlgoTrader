# Results: "Monday long" and "60-minute initial-balance breakout" interpretation on NQ/MNQ, with a prop-firm overlay

Branch `research/reddit-monday-ib-2026-12` (based on `feature/prop-firm-simulator` @ `0bfa0e2`).
Pre-registration: `PREREG_MONDAY_IB.md` (with amendment 1). This is an **interpretation** of an
undisclosed Reddit rule set; it does not reproduce the author's screenshot and does not claim to.

## 1. Foundation

- Starting state: the prop-firm branch built clean and passed 16 tests (39 prop checks). Working
  tree clean. Local data had no NQ/MNQ; 1-minute `NQ.v.0` 2022-01-02 to 2026-11-30 was pulled from
  Databento with the remaining account credit ($6.35; `results/monday-ib/data_manifest.json`
  has the SHA-256, request and the 20 contract intervals). MNQ economics are applied to NQ prices.
- Prior exposure: this project had examined NQ only at hourly (2010 to 2018) and daily (2011 to
  2018) resolution and never for an opening-range or Monday rule. The Reddit author's development
  window is unknown, so no period is pristine with respect to the idea.
- DeepSeek prop-rule layer: reviewed in `docs/PROP_FIRM_SIM.md` (section "Independent review").
  Three defects fixed with regression tests (DST via `session_tz`; runner believing a refused
  fill; range anchored at the Globex open instead of the cash open). The rule figures themselves
  (Topstep 50K: $3,000 target, $2,000 trailing-EOD MLL, 55% consistency, 2 days, 5 minis) are
  DeepSeek's 2026-12-01 reading and **could not be re-verified online in this session**; the
  consistency percentage is run at both 55% and 50%.
- Backend: `scripts/monday_ib_backtest.py` (replay, per-event trace, tz-aware Python port of the
  rules layer for path-dependent multi-start runs); `tests/monday_ib_tests.py`, 33 checks:
  Monday vs non-Monday, IB built from the first 60 bars only, breakouts both ways, no breakout,
  range filter, gap through a stop, same-bar stop and target, forced 15:58 exit, combined-arm
  simultaneous signal and one-position limit, missing 09:30 bar, incomplete IB, holiday half
  session, prop breach from unrealised loss, adverse intrabar extreme, forced flatten at 15:10 CT,
  DST boundary, trailing EOD threshold and pass logic. C++: 44 prop checks, 16/16 ctest.

## 2. Development stage, 2022-01-03 to 2024-06-28 (1 MNQ, base costs $0.62/side + 1 tick)

Run `research/monday-ib/runs/dev_20261203T035028Z` (the first run, `dev_20261203T034402Z`, is
kept; it traded 15 holiday half sessions and is superseded by amendment 1).

| Arm | Trades | Gross | Fees | Net | Mean | t | Win | PF | Net w/o top 5 | Realised DD | MTM DD (lower bound) | Stress net | Exits stop / target / time |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| M Monday long | 110 | $2,781 | $136 | **$2,644** | $24.0 | 1.00 | 50% | 1.26 | −$201 | $1,802 | $1,883 | $2,460 | 36 / 0 / 74 |
| B IB breakout | 543 | $4,617 | $673 | **$3,943** | $7.3 | 1.01 | 46% | 1.11 | $1,681 | $2,757 | $2,814 | $3,079 | 264 / 111 / 168 |
| C combined | 568 | $8,359 | $704 | **$7,655** | $13.5 | 1.70 | 47% | 1.18 | $4,798 | $2,042 | $2,100 | $6,747 | 257 / 96 / 215 |

By year (net): M 2022 −$742, 2023 +$3,432, 2024H1 −$46. B 2022 +$4,381, 2023 +$774, 2024H1 −$1,211.
C 2022 +$4,439, 2023 +$4,234, 2024H1 −$1,019. Skips: 21 holiday or early-close sessions, 29 IB
range-filter days, 50 days with no breakout, 85 IB signals ignored while the Monday long was open.

Controls (same windows, same costs): always-long 09:31 to 15:58 every day −$0.95 per day (n = 622);
always-long Mondays **+$30.7 per Monday** (n = 111, t 1.06), Tue −$8.3, Wed −$13.5, Thu −$13.7,
Fri +$4.5. Random-entry with arm B's geometry: p50 −$1,724, p95 +$4,227; **B sits at the 94th
percentile**.

### Verdicts against the pre-registered criteria

- **M fails**: t = 1.0 (< 2); net without the top 5 trades is negative; and it does not beat the
  always-long-Monday control ($24.0 vs $30.7 per trade), so the stop subtracted value.
- **B fails**: t = 1.0; below the random-entry 95th percentile (94th).
- **C fails**: t = 1.7; it does beat max(M, B) by more than 10% and is positive without its top
  five trades, but the significance bar is not met.
- **No arm proceeds to the 2024-07 to 2026-06 evaluation window, which remains unexamined.**

What the development numbers say, for the record: the only structure present is the Monday
long-only drift (the day-of-week table), which is a known calendar effect with a long published
decay history, and it carries 2023 almost entirely. The IB breakout is barely above its random
control and lost money in 2024H1; the combined arm's apparent improvement is the sum of two
marginal positives sharing the same Monday trades.

## 3. Prop-firm simulation (Topstep 50K rules as recorded, 1 MNQ, 30 monthly fixed starts in development)

| Arm | Starts | Passed | Failed | Unresolved at stage end | Median sessions to pass | Median sessions to fail | Median window / 21-session spacing |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| M | 30 | 18 | 0 | 12 | 281 | n/a | 13.4× |
| B | 30 | 7 | 17 | 6 | 126 | 229 | 8.4× |
| C | 30 | 16 | 6 | 8 | 151 | 81 | 6.1× |

Reading: with one micro contract the Monday arm never breaches (its loss per trade is a few
hundred dollars against a $2,000 floor) but needs about **14 months** of sessions to reach $3,000,
so most windows are unresolved; the IB arm breaches in 17 of 30 starts (every start from
2022-08 to 2023-12 ends in a breach); the combined arm passes 16 of 30 in a median of 7 months.
Consecutive windows overlap 6 to 13 times over, so these are **not independent trials**: the 30
starts contain roughly 2 to 5 independent outcomes per arm. Breaches are forced liquidations at
the breach bar (one per failed window). Monthly Combine fees ($85 to $95 per DeepSeek's reading)
over a 7 to 14 month median path would be $600 to $1,300 per attempt, which is of the same
order as the arms' total development net; this is reported, not modelled as a rule. Funded-phase
payout economics are **not modelled** (rules not verified).

Consistency sensitivity (55% vs 50% best-day rule), arm C
(`research/monday-ib/runs_sensitivity_consistency50/`): identical outcomes (16 passed, 6 failed,
8 unresolved, median 151 sessions to pass). With one micro contract no single day comes near half
the target, so the consistency rule never binds; the ambiguity in the published percentage is
immaterial at this size.

## 4. Deliverables

- Branch and commits: `research/reddit-monday-ib-2026-12` (see `git log`); not merged anywhere.
- Pre-registration with amendment: `docs/research/2026-12-03/PREREG_MONDAY_IB.md`.
- Data manifest: `results/monday-ib/data_manifest.json` (raw bars are git-ignored, hash recorded).
- Per-trade outputs, traces, prop run tables and the first-start prop event logs:
  `research/monday-ib/runs/dev_20261203T035028Z/`.
- Commands: `python3 scripts/monday_ib_backtest.py --bars results/monday-ib/NQ_v0_1m_2022_2026_bars.csv --stage dev --arms M,B,C --rules configs/prop-topstep-50k.conf --seeds 200`;
  tests: `python3 tests/monday_ib_tests.py`, `ctest --preset dev`.

## 5. Boundaries respected

No broker order, no prop-firm purchase, no order submitted or cancelled, no automated trading
enabled, no change to the GC sampler, the approved baseline or any journal, no subscription
change; $6.35 of pre-approved Databento credit used. New output directories; the superseded run
is preserved.

## 6. Does this justify shadow observation?

No. All three arms fail their pre-registered development criteria, the only robust component is a
Monday long-only drift that the arm's own stop makes worse, and the prop simulation shows that at
the one-contract size compatible with a $2,000 trailing floor the path to a $3,000 target is
measured in many months with heavily overlapping outcomes. The evaluation window is intact for a
better-specified version if one is ever proposed; nothing here supports a prospective run.
