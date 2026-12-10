# Audit: can the June–October sample support a conclusion?

**Verdict: no, not as proposed — and the reason is fatal to the plan, not to the idea.**

The six-month 5-minute file is the **Dec-2026 contract for its entire length**. In June–August
that month was deferred and traded at **0.1–0.3% of the front month's volume**. Running the arms
on it would have been a deferred-contract backtest of a market nobody was trading.

The front contracts are obtainable **without a purchase**: `reqContractDetails` with
`includeExpired=true` resolves the expired months, and their historical bars are still served.
With that, a corrected series was built and the already-declared arms were run on it. The result
is in §8, and it reverses the November–December picture.

## 1. Contract identity and liquidity

Every bar in `probe-5min-front-6m/bars.csv` came from `mnq-2026-12.inst.csv`: **con_id
815824267, expiry 2026-12-18, multiplier 2, tick 0.25, CME**. It is one contract, not a
continuous series.

Daily volume of that contract, from the file itself (5-minute bars, extended hours):

| Period | Sessions | Volume range | Zero-volume bars | Flat bars |
| --- | ---: | ---: | ---: | ---: |
| 2026-06-12 → 2026-06-18 | 6 | 396 – 2,372 | 18–60% | 38–78% |
| 2026-06-22 → 2026-09-11 | 58 | 2,425 – 34,625 | 0.4–12% | 1.8–27% |
| 2026-09-14 → 2026-10-26 | 30 | 980,967 – 3,726,530 | 0% | 0% |

The break is between 2026-09-11 (34,625) and 2026-09-14 (980,967) — a 28× step, then another
2× by 2026-09-16. That is a liquidity migration, not a data artefact.

**No bid/ask evidence exists for MNQ at any date.** The only quote data this account can read is
delayed GC top-of-book (the sampler); `type 1` returns error 354 on this login. Volume and
trade-frequency are therefore the only liquidity evidence available, and that limitation is
carried into every claim below.

## 2. Comparison with the contemporaneous front contract

Not inferred from December/March. Expired months were resolved directly:

| Contract | con_id | expiry | role |
| --- | --- | ---: | --- |
| MNQ Jun-2026 | 770561201 | 2026-06-18 | front until expiry |
| MNQ Sep-2026 | 793356225 | 2026-09-18 | front from 2026-06-18 |
| MNQ Dec-2026 | 815824267 | 2026-12-18 | front from the roll, §5 |

Same sessions, three contracts, volume in contracts:

| Session | Jun-2026 | Sep-2026 | Dec-2026 | Dec as % of liquid month |
| --- | ---: | ---: | ---: | ---: |
| 2026-06-16 | 394,080 | – | 1,704 | **0.4%** |
| 2026-06-18 | 31,168 | – | 2,372 | **7.6%** |
| 2026-07-14 | – | 2,726,737 | 5,455 | **0.2%** |
| 2026-08-14 | – | 1,925,425 | 3,513 | **0.2%** |
| 2026-09-11 | – | 2,216,394 | 34,625 | **1.6%** |
| 2026-09-15 | – | 396,169 | 1,615,889 | 408% (roll) |
| 2026-09-18 | – | 32,387 | 1,926,562 | Sep expiry, two sessions after the roll |

So the proposed June 11 – October 26 window is **three regimes**: a Jun contract into expiry,
the Sep contract as the liquid month, and Dec only from mid-September. A single-contract file
covers at most the last of those.

## 3. What this means for the proposed run

It cannot be called a realistic executable backtest: for 60 of the 92 sessions the instrument in
the file was not the instrument anyone could have traded, and 78% of its bars in June were flat
with no trade at all. Any P&L from it would describe a market that did not exist.

It can be run as a diagnostic. §8 is that diagnostic — **on the corrected series**, which is
strictly better than the deferred file and still only 5-minute resolution.

## 4. Cheapest route to the correct data (no purchase)

Already used here, and it is free:

```sh
./build/ibkr/algotrader ibkr-contract --symbol MNQ --sec-type FUT --exchange CME \
  --expiry 202609 --include-expired --port 4002 --account DUR336102
# -> 793356225  MNQ FUT CME USD  expiry 20260918  multiplier 2  minTick 0.25

./build/ibkr/algotrader ibkr-history --instruments <catalogue row for 793356225> \
  --bar-size "5 mins" --duration "3 M" --end-time "20260921-22:00:00" --extended-hours \
  --output research/.../probe-sep2026-3m
```

`includeExpired` is a new optional parameter on `resolve_contracts` (default false, so no other
path changes) plus a bare `--include-expired` switch on `ibkr-contract`. Expired contracts carry
no `tradingHours`, so session hours must come from the exchange calendar, as they already do.

**Still missing without a purchase:** 1-minute bars for June–October. Only 5-minute came back
for the expired months in the time available; 1-minute would need the same per-month pulls and
may still be clipped to a rolling window. Paid CME/Databento history would settle resolution,
but nothing has been purchased and nothing should be until you say so.

## 5. Roll procedure, point-in-time

Rule (from volumes only, never from expiry): the next quarter's volume exceeds the front month's
at a session close, **confirmed on a second consecutive session**, and is applied from the next
session open.

| Session | Sep-2026 | Dec-2026 | Dec/Sep | Decision |
| --- | ---: | ---: | ---: | --- |
| 2026-09-14 | 1,271,547 | 980,967 | 0.77 | no |
| 2026-09-15 | 396,169 | 1,615,889 | 4.08 | first confirmation |
| 2026-09-16 | 276,780 | 2,144,015 | 7.75 | **confirmed → roll from 2026-09-17** |
| 2026-09-18 | 32,387 | 1,926,562 | 59.49 | Sep expiry, two sessions late |

Recorded in `stitch-manifest.json`: contracts `770561201 → 793356225 → 815824267`, seam sessions
2026-06-24 and 2026-09-17, decision timestamp 2026-09-16 close, applied 2026-09-17 open. The
expiry date (2026-09-18) is **two sessions after** the liquidity roll — using it would have kept
the dying contract for the two worst sessions of its life.

No price adjustment is applied across the seams: these are outright contracts whose prices are
comparable at the roll, and the prop rules are dollar thresholds that a ratio-adjusted series
would misstate. Seam sessions are recorded so a reader can exclude them.

## 6. Simulator audit: exact sequence

Per session, per trade, in this order:

1. `plan()` (Arms.hpp) picks the session's signal from bars only — no simulator calls, no
   look-ahead beyond the bar being processed.
2. `sim.fill(entry_ts, side, qty, entry_fill)` — entry fill with adverse slippage already
   applied; fees charged immediately.
3. For each bar from entry+1 to the planned exit: `sim.mark(close)` then
   `sim.extremes(high, low)`. The threshold is tested at the **adverse extreme**, and the
   account equity used is `balance + unrealised` (Topstep: "If your balance hits it at any point
   during the trading day, **including on unrealized P&L**, your account is liquidated
   immediately" — help.topstep.com 8284204, retrieved 2026-12-09).
4. `sim.fill(exit_ts, opposite, qty, exit_fill)` — stop, target or deadline exit, fees charged.
5. If the simulator went flat before the planned exit, the trade is booked as
   `firm_liquidation` and priced from the simulator's own balance delta.
6. `end_day()` at the trading-day roll: forced flat (already flat by construction), day P&L,
   **EOD trailing MLL update**, then `try_pass()`.
7. Trailing MLL: `mll = max(mll, balance − 2000)` capped at the $50,000 start, raised only at
   a session end — matching the configured `trailing_eod` + `mll_locks_at_start_balance`.

**A defect found by this audit and fixed:** the arm deadline was `1339` minutes after the 17:00
open, which is **15:19 CT**, not 15:09. Every left-open position was therefore closed by the
rules layer's own 15:10 flatten, not by the arm, and 19 of 24 ORB trades were mislabelled
`firm_liquidation`. Correct offset is **1329** (420 + 909). The predeclaration's parenthetical
("offset 1340") carried the same arithmetic error; the stated rule (15:10 CT) was right and the
implementation was not. Corrected results differ from `RESULTS.md`:

| Arm (Nov–Dec, research/base) | As reported | After the fix | Delta |
| --- | ---: | ---: | ---: |
| Monday long | −13.44 | −13.44 | 0 |
| Cash-open ORB | +5,149.24 | **+5,139.74** | −9.50 |
| Combined | +4,357.50 | **+4,349.50** | −8.00 |
| Control | +239.52 | +239.52 | 0 |

**Entry-bar ambiguity, both directions.** Policy is now explicit and switchable:
`stop_only` (default), `ignore_both`, `both_sides`. Synthetic tests prove all three diverge on
the same fixture, including the case that matters: a bar clears the target but the next bar takes
the stop — `both_sides` books +$200, the other two book −$100 on the same trade. Continuing past
an ignored target therefore does not merely delay the exit; it can convert a winner into a loser
and change every subsequent threshold reading.

Measured exposure in the two samples:

| Sample | Entry bars spanning both levels | Max(bar range ÷ stop-to-target) |
| --- | ---: | ---: |
| Nov–Dec, 1-minute | 0 of 82 | 0.47 |
| Nov–Dec, aggregated to 5-minute | 2 of 82 (both control) | 1.05 |
| Jun–Oct, 5-minute | see §8 | — |

Policy sensitivity, Jun–Oct 5-minute, research/base:

| Arm | stop_only | ignore_both | both_sides |
| --- | ---: | ---: | ---: |
| Monday long | +45.18 | **+320.18** | +45.18 |
| Control | −527.08 | **+128.42** | −527.08 |
| ORB | −1,409.68 | −1,409.68 | −1,409.68 |

A $655 swing on the control from one defensible convention. **The 5-minute series cannot resolve
the time-based arms' entry bar**, so no Monday or control number from it can be called
conservative, let alone precise. The breakout arm is unaffected because its entry bar rarely
spans the stop and the target (max 8–19% of the distance).

**Forced liquidations.** Now priced at the adverse extreme with both sides' fees. Test:
40 MNQ long, threshold at $2,000, a bar dipping to 19,974 and closing at 20,020 → liquidation at
19,974 for −$2,080 minus both fees, not at the recovering close and not neatly at the threshold.
On the Nov–Dec sample the adverse-extreme check fired on **0 trades** (no breach); on Jun–Oct it
fired and failed the account on 2026-07-13 (ORB) and 2026-07-14 (combined).

**Early close and DST.** Deadline = `min(15:09 CT, session_close − 1 min)`; the schedule is built
from CME rules through the tz database, so DST is not hand-rolled. 2026-11-26 flattened at
17:59Z (11:59 CT), 2026-11-27 at 18:14Z (12:14 CT). Jun–Oct contains two early closes in data
(2026-07-03, 2026-09-07, both 228×5-minute bars = 19h) and one that cannot be checked — 2026-06-19
is a gap between the Jun and Sep contracts. A test asserts no position survives past the
deadline.

**Pass timing, consistency, threshold.** `try_pass()` runs only at a session end and requires
**balance** (realised) ≥ the target, ≥ 2 trading days, and the consistency condition — the firm's
own example is "Earn $3,000 and your balance is $53,000" (8284197). That is deliberately
different from the threshold, which is tested on **open** P&L: a threshold check is not a pass.
The cost of the EOD-only choice is measurable — on the Nov–Dec ORB run the balance first crossed
+$3,000 at a trade close on **2026-11-19 21:09Z**, but the pass was declared at the **2026-11-20
15:33Z** session end, allowing one more trade. A firm that recognises a pass intraday would have
stopped a session earlier; both readings are defensible and the repository implements one.
Consistency is `effective_target = max(3000, best_day ÷ 0.55)` in
`percent_of_profit_target` mode; the alternative reading (`best_day ÷ total_profit`) is a config
switch. The trailing threshold matched the config in every run (49,004.76 → 49,607.28 → 49,758.80
→ 49,969.86 → 50,000.00 on the Nov–Dec ORB run, never decreasing).

## 7. Independence

- **June–October was never traded by any arm** before this audit — but its *coverage* was
  inspected when the pull was made, and that inspection is what produced the recommendation to
  use it. It is unseen in outcome, not in metadata.
- **The cash-open anchor was chosen after the November–December sample had been inspected**, and
  after both anchors had been run. That selection cannot be undone; the disclosure stands in
  `PREDECLARATION.md` and applies to any test on any window.
- The arm parameters (09:30 CT, 50 points, 2R) were fixed before any arm result. The deadline
  offset was wrong until this audit, which is a harness defect, not a parameter search.
- Nothing in this repository can be called out-of-sample for the ORB arm: its two anchors were
  both chosen and evaluated on data already seen.

## 8. Results on the corrected Jun–Oct series

92 sessions, 2026-06-16 → 2026-10-26, stitched front contracts, 5-minute bars,
`bars/mnq-stitched-jun-oct-5min.csv` sha256 `d423cab1…b2bfe`, seams 2026-06-24 and 2026-09-17,
3 sessions missing (06-19, 06-22, 06-23) between the Jun and Sep contracts.

| Arm | Trades | Gross | Net (base) | Net (stressed) | Worst | Max DD | Verdict (evaluation) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Monday long | 18 | n/a | **+45.18** | −22.50 | −102.24 | 508.68 | no verdict |
| Cash-open ORB | 82 | n/a | **−1,409.68** | −1,718.00 | −919.24 | 5,546.08 | **FAIL 2026-07-13** |
| Combined | 84 | n/a | **−1,812.16** | −2,128.00 | −919.24 | 5,913.32 | **FAIL 2026-07-14** |
| Control | 92 | n/a | **−527.08** | −873.00 | −102.24 | 1,856.14 | no verdict |

Evaluation mode stopped the ORB after 15 trades at −$739.10 (breach at equity 49,261.52 against
a threshold of 49,265.52) and the combined arm after 16 at −$751.34.

By month (research/base, net):

| Arm | Jun | Jul | Aug | Sep | Oct |
| --- | ---: | ---: | ---: | ---: | ---: |
| Monday | +197.76 | −408.96 | +388.80 | −23.46 | −108.96 |
| ORB | +496.56 | **−3,611.28** | +613.68 | −843.30 | +1,934.66 |
| Combined | +311.06 | **−3,392.78** | +772.20 | −1,405.30 | +1,902.66 |
| Control | +182.08 | −1,058.52 | +552.96 | −663.78 | +460.18 |

**The arm that "passed" in November–December fails in June–July.** Same rules, same code, a
different regime: the ORB's entire November–December result came from 19 trades in a trending
month, and July alone lost $3,611. Neither result is an edge; both are one regime each.

## 9. What this audit changes

1. The proposed June–October run is **not a realistic backtest**; the deferred file is a
   diagnostic at best and is superseded by §8.
2. The 5-minute series **cannot resolve the time-based arms** — a $655 convention swing — so
   Monday and control conclusions need 1-minute data for June–October.
3. The deadline offset was wrong by 10 minutes in every earlier arm result; corrected numbers are
   in §6 and supersede `RESULTS.md`, whose run outputs remain in git at `efa0e08`.
4. Nothing here is a payout, a probability of passing, or an edge. One evaluation path is one
   path.

## 10. Recommendation

Do not run the deferred-contract version at all. If June–October is wanted, the order of work is:
pull 1-minute bars for Sep-2026 (and Jun-2026 if 1-minute survives that far), rebuild the stitch
at 1-minute, then run the frozen arms and report both entry-bar policies. If 1-minute is not
served for expired months, the time-based arms are simply not measurable there and should be
reported as such rather than run on 5-minute bars. Paid history (CME via Databento) would fix
resolution, coverage and bid/ask at once — **no purchase has been made and none should be until
you decide**.
