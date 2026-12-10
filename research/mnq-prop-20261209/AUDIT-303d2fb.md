# Audit of the frozen MNQ experiment at `303d2fb`

Read-only audit of the runs, the bars they consumed and the seam between contracts. No parameter
was changed; the only code changes are two defect fixes described in §5, and every earlier output
is preserved (`arms-jun-sep-1min-prefix/`, `arms-jun-sep-5min-prefix/`, `arms-jun-oct-preserved/`).

## 1. Trade-level comparison (not totals)

Every trade in every arm was paired by session and compared field by field:

| Arm | Trades | Entry/exit timestamps differ | Entry/exit prices differ | Net differs |
| --- | ---: | ---: | ---: | ---: |
| Monday long | 13 | 10 | **0** | 0 |
| Cash-open ORB | 61 | 60 | **0** | 0 |
| Combined | 63 | 60 | **0** | 0 |
| Control | 69 | 54 | **0** | 0 |

Examples (1-minute → 5-minute, same trade):

| Session | 1-minute | 5-minute | Fill prices |
| --- | --- | --- | --- |
| 2026-06-17 | 14:47 → 20:09 flatten | 14:45 → 20:05 flatten | 30,004.50 / 29,743.00 both |
| 2026-06-24 | 14:46 → 17:16 stop | 14:45 → 17:15 stop | 29,843.75 / 29,525.00 both |
| 2026-07-10 (control) | 14:30 → 14:32 stop | 14:30 → 14:30 stop | −102.24 both |

**Why the nets agree exactly.** All four arms trade *price levels*, not bar closes:

- Entry is `max(range_high, bar_open)` for the breakout, or `bar_open` at a fixed clock minute for
  the time-based arms. In practice the breakout entry is the range edge itself, and the 09:30 CT
  open is the same first trade whichever grid you group it into.
- Stop is the opposite range edge (breakout) or entry − 50 points (time-based); target is 2R.
  Both are levels, independent of bar size.
- The deadline flatten uses the last bar's close, and the 5-minute bar ending 20:05 and the
  1-minute bar ending 20:09 *end at the same instant* (20:09:59), so they carry the same close.

Resolution therefore changes **when** a level is first observed, not the price at which it is
assumed filled. That is a property of the rule design, not independent confirmation of the P&L —
and it is also the model's main optimism: any bar that trades through a level is assumed to fill
exactly at it, with no queue and no gap slippage beyond one tick.

## 2. Independent verification that each run consumed its own bars

| Check | Result |
| --- | --- |
| Input hashes | `bars/mnq-stitched-jun-sep-1min.csv` = `35b81189…0ff9`, `…-5min.csv` = `486b9316…fe90`; both match the manifest |
| Timestamp grid | 412 entry/exit timestamps per run. 1-minute: **244 off** the 5-minute boundary; 5-minute: **0 off** |
| Determinism | re-running the 5-minute ORB into a fresh directory reproduces `trades.csv` **byte-identical** |
| Input dependence | deleting one session (2026-07-15, 84 bars) from a copy of the 5-minute file drops the ORB from **61 to 60 trades** and changes net from −3,135.14 to −3,025.90 |
| Signal reuse | impossible to have occurred: the 1-minute run's exits land on minutes the 5-minute grid cannot express (14:47, 17:16), and the mutation changes the output |

The 5-minute entries are never finer than 5 minutes, the 1-minute entries frequently are, and a
mutated input changes the result: the two runs are independent evaluations of the same rule.

## 3. The ambiguous sessions

Two control entries had a 5-minute bar whose range covered the whole 150-point stop-to-target
distance:

| Session | 5-minute bar range | 1-minute outcome | 5-minute outcome |
| --- | ---: | --- | --- |
| 2026-07-10 | 279.75 ≥ 150 | stop at 14:32, −102.24 | stop at 14:30, −102.24 |
| 2026-07-14 | 151.00 ≥ 150 | target at 14:34, +197.76 | target at 14:35, +197.76 |

Both agree because the default `stop_only` policy tests the adverse side first, which is what the
1-minute data shows actually happened. Under `ignore_both` they would not agree: that policy gives
−972.06 on 1-minute and −860.06 on 5-minute for the control.

## 4. The July 2 / July 9 breach difference

Originally the combined arm breached on **2026-07-02** at 1-minute but **2026-07-09** at
5-minute. That was a defect, not resolution noise.

**Cause.** The runner checked the loss threshold on every bar *after* the entry bar, but skipped
the entry bar itself. At 1-minute, an adverse extreme that printed one minute after the fill lands
in the *next* bar and is checked. At 5-minute, the same extreme lies inside the entry bar's
five-minute range and was invisible. With equity sitting $1.04 above the threshold (49,264.48 vs
49,265.52), that single omission decided which week the account failed.

**Fix.** The entry bar's adverse extreme is now passed to the threshold check as well (the same
"adverse first" assumption the exit logic already used), and a liquidation now records the bar it
happened on instead of the planned exit. After the fix:

| Arm | 1-minute | 5-minute |
| --- | --- | --- |
| ORB | breach 2026-07-13 **15:13Z**, 18 trades, 49,365.18 | breach 2026-07-13 **15:10Z**, 18 trades, 49,351.68 |
| Combined | breach 2026-07-02 **14:31Z**, 11 trades, 49,263.86 | breach 2026-07-02 **14:30Z**, 11 trades, 49,263.86 |

Same day, same trade count, same balance to within $14. Research-mode P&L is unchanged by the fix
(−3,135.14 etc.) because no research run liquidates.

## 5. Seam and session calendar

**Juneteenth is verified in both series.** Session 2026-06-19 runs 2026-06-18 22:00Z (17:00 CDT)
to 2026-06-19 16:59Z (11:59 CDT): **1,140 one-minute bars** and **216 five-minute bars**, an exact
19-hour session because the exchange closes at 12:00 CT. The arms' deadline moves with it: the
1-minute flatten is at 16:59Z, the 5-minute at 16:55Z (its last bar inside the deadline).

**The Jun → Sep seam was chosen by data availability, not by observed liquidity — and that was
wrong.** At build time the Jun contract's last bar (2026-06-18 20:59Z) and the Sep contract's first
(2026-06-18 22:00Z) did not overlap, so no volume comparison was possible and the builder assigned
the Jun contract through 2026-06-18. A later pull of the Sep contract for 2026-06-16…06-19 created
the overlap, and it shows the opposite of what the seam assumed:

| Session | Jun-2026 volume | Sep-2026 volume | Sep/Jun |
| --- | ---: | ---: | ---: |
| 2026-06-17 | 224,716 | 3,084,775 | **13.7×** |
| 2026-06-18 | 31,168 | 2,583,836 | **82.9×** |

By the same two-session rule used for the Sep → Dec roll, the roll belongs on **2026-06-17**, not
2026-06-19. The two contracts differ by a median of **316 points** on those days (range 127–498,
the variance itself a symptom of the thin Jun book).

A liquidity-corrected series was therefore built (`bars/mnq-stitched-jun-sep-{1min,5min}-liq.csv`,
sha `1d88fb26…` / `c47501de…`) and the same frozen arms run on it:

| Arm | Availability seam (as audited) | Liquidity seam (corrected) | Δ |
| --- | ---: | ---: | ---: |
| Monday long | −43.62 | −43.62 | 0 |
| Cash-open ORB | −3,135.14 (61 trades) | −3,010.38 (62) | +124.76 |
| Combined | −3,489.12 (63) | −3,364.36 (64) | +124.76 |
| Control | −1,211.56 (69) | −1,311.56 (69) | −100.00 |

Under liquidity, ORB trades 2026-06-18 that the availability seam skipped, and its 2026-06-17
entry is 315 points higher. **The verdicts do not move:** ORB still fails on 2026-07-13 under both
seams, and combined still fails on 2026-07-02. Two of 69 sessions are affected.

**Sep → Dec** remains a liquidity-supported roll: Dec/Sept volume 4.08 on 2026-09-15 and 7.75 on
2026-09-16 → applied 2026-09-17, two sessions before the Sep expiry. That decision has observed
overlap and a recorded decision timestamp.

## 6. November–December and June–September, side by side

| | Nov–Dec sample | Jun–Sep sample |
| --- | --- | --- |
| Instrument | Dec-2026 front month, 1-minute | Jun-2026 → Sep-2026, stitched, 1-minute and 5-minute |
| Window | 2026-11-02 → 12-08, 27 sessions | 2026-06-16 → 09-18, 69 sessions |
| Selection history | **inspected and partly explored**; both breakout anchors were run before the cash-open choice, so every number here is in-sample | **not traded before**, but coverage was inspected when pulled; the anchor choice was made on the earlier sample |
| Roll | none (single contract) | Jun→Sep by availability (wrong, see §5) or liquidity (corrected); Sep→Dec by volume |
| Ambiguity policy | 1-minute: 0 of 82 entry bars span both levels | 1-minute 0 of 206; 5-minute 2 of 206 (control) |
| Prop-rule assumptions | $50k, $3k target, $2k EOD-trailing MLL locking at $50k, 55% consistency, 2 min days, 50 micro, flat 15:10 CT | identical config, unchanged |
| Costs | $0.62/side + 1 tick base; $1.50 + 3 ticks stressed | identical |
| ORB result (research, base) | **+5,139.74** | **−3,135.14** (availability) / −3,010.38 (liquidity) |
| Evaluation outcome | **pass** 2026-11-19 21:09Z at 53,043.88 | **fail** 2026-07-13, 49,365.18 |
| Monday arm | −13.44 (6 trades) | −43.62 (13 trades) |
| Control | +239.52 (27) | −1,211.56 (69) |
| Known gaps | in-sample selection; one contract; one regime | two sessions depended on the seam; 5-minute cannot resolve the time-based arms under `ignore_both`; no bid/ask anywhere |

The two samples disagree in sign. That is the most important result in this repository: the rule
has no demonstrated edge, and the November–December pass is one favourable month on data used to
choose the arm.

## 7. Freeze

Frozen artifacts and hashes are in `FROZEN.md`, written from the files on disk after the fixes.
Nothing else about the experiment changes: parameters, costs, rules and the 15:10 deadline stay as
predeclared.

**Audit verdict: the mechanics pass** — the runs are independent, deterministic, input-driven, the
calendar and the Juneteenth session are correct, and both defect fixes are tested. **The seam
needed correcting**, and the corrected numbers are reported above without replacing the originals.

**Recommendation: a forward shadow test, not another look at this data.** Keep the four arms
exactly as frozen, run them forward from a date after 2026-12-10 on live paper data (the sampler
pattern already exists; no orders), and judge them on the next 40–60 sessions with the same
costs and the same evaluation rules. Do not re-optimise the 50-point stop, the 2R target, the
09:30 CT entry or the 08:30–09:30 range on either historical window — the November–December
result is already contaminated and the June–September result is the counter-example that proves it.

If a different research idea is preferred, the honest one is a liquidity study, not a rule: the
June book's 127–498 point basis noise and 60–78% zero-volume bars are the reason the sample had
to be rebuilt twice, and none of the arms can be evaluated properly without knowing how much of
that noise a real fill would have paid.
