# Edge search, pre-registration (written before any strategy run)

Date: 2026-12-01. Branch: `research/edge-search-2026-12`. Script: `scripts/edge_search.py`.
This note is committed before the first `--stage dev` run; any later change is a new experiment.

## Data (free, no account, limited provenance)

- Yahoo Finance `GC=F`, 1-hour bars, pulled 2026-12-01T08:19Z via `scripts/yahoo_pull.py`.
  CSV SHA-256 `a0a76c10744d2c762ef5eb9c2833628eae9d658fa343e02c1d47617634506941`, 13,764 rows,
  2024-07-11T04:00Z to 2026-12-01T08:09Z. Bars are open-stamped UTC (verified: 15-minute bars
  aggregate exactly onto them). Volume is unreliable and is not used.
- `GC=F` is Yahoo's front-month stitch with an undocumented roll. `MGC=F` was also pulled but
  sits on a different contract month for weeks at a time before 2025-08 (closes differ by $25 to
  $57), so **only `GC=F` prices are used**; P&L is sized as 1 MGC (multiplier 10, tick 0.1 = $1).
- Known defects handled in code: one off-grid partial live bar (dropped); 24 bars at :30
  (dropped); some sessions open at 19:00, 20:00 or 00:00 ET (missing evening bars: windows that
  need those bars are skipped and counted); intra-session jumps with |open/prev close − 1| > 0.5%
  are flagged as possible roll or data glitches and any trade whose window contains one is skipped
  and counted.
- Session: Globex gold, 18:00 to 17:00 ET; trade date = ET date of the bar shifted by +6 h; hour
  slots are ET bar-start hours 18..23 then 0..16 (23 bars). DST handled by the tz database.

## Stages

- **Development:** trade dates 2024-07-15 to 2025-09-30 (~14.5 months).
- **Evaluation:** trade dates 2025-10-01 to 2026-11-27 (~14 months). Run **once**, only for arms
  that pass development, after the development summary is committed.
- Trade date 2026-12-01 (partial) and anything after is excluded.
- Honesty note: the literature has examined gold session effects through 2025/2026, so the
  evaluation period is unexamined by *this project only*. A genuinely unexamined window is
  prospective (2026-12 onward).

## Cost model (per side, 1 MGC)

| | Commission + exchange + NFA | Slippage | Adverse tick rounding |
| --- | --- | --- | --- |
| Base | $0.96 (IBKR 0.25 + COMEX 0.70 + NFA 0.01) | 1 tick ($1.00) | yes (buy up, sell down to 0.1) |
| Stress | $1.20 | 3 ticks ($3.00) | yes |

Sources: IBKR futures commissions and COMEX fee pages, NFA fee notice (see `forums_fees.md`).
Entries and exits are modelled at the **open of the named bar** (a market order at the clock),
never at a close, except where stated.

## Arms (frozen)

### W1 "Asia long"
Buy at the open of the 18:00 ET bar, sell at the open of the 02:00 ET bar (8 h). No stop.

### W2 "NY short"
Sell at the open of the 08:00 ET bar, buy at the open of the 16:00 ET bar (8 h). No stop.
(Hourly data cannot place 08:30; the 08:00 anchor is declared now and holds through the 08:30
release.)

### M1 "Intraday momentum, legacy pit close"
Signal = sign(open(13:00) − open(18:00)) of the same trade date. Trade in the signal direction
from the open of the 13:00 bar to the open of the 14:00 bar. Flat if the signal is zero.

### M2 "Intraday momentum, Globex close"
Signal = sign(open(16:00) − open(18:00)). Trade from the open of the 16:00 bar to the **close**
of the 16:00 bar (session end; this exit-at-close is optimistic by about one tick and is noted).
Also report the OLS slope and t-statistic of the last-hour return on the prior-session return.

### C1 "CRT at 1-hour resolution" (labelled variant of the production rule)
Candles = 4 hourly bars starting 18:00, 22:00, 02:00, 06:00, 10:00 ET. Adjacent same-session
pairs only. Sweep exactly one boundary and close strictly inside both. Enter at the open of the
next hourly bar (02:00, 06:00, 10:00; the 14:00 entry is skipped because a 4 h hold would end
after 17:00). Stop at the sweep extreme, target at the opposite range edge, maximum hold 4 bars,
stop wins ties, gap through stop fills at the open, target fills on touch, slipped entry at or
beyond a level is rejected, one position at a time. Costed at base, stress, and additionally at
the production-style 2 bps and 10 bps per side for comparability.

### Controls (run alongside, reported, never selected from)
- **Hour-of-day table** (dev only): mean and t of open-to-open return for each of the 23 hourly
  slots, long only.
- **Exhaustive 8 h anchors** (dev only): all 16 possible 8 h windows × long/short, base cost.
  W1 and W2 are reported with their rank among the 32.
- **Random daily anchor:** 500 seeds; each seed draws a random 8 h window start per trade date
  and a random direction; percentile of W1 and W2 against the seed distribution.
- **CRT clock-only:** always long and always short at 02:00, 06:00, 10:00 ET for 4 h, no
  stop/target, same costs.
- **CRT random direction:** at each actual CRT entry, direction is random; stop and target
  distances are mirrored; 500 seeds; percentile of C1's net.
- **Buy-and-hold:** 1 MGC from the first to the last session open of the stage, price return only.

## Failure criteria (decided now)

An arm **fails development** if any of: base-cost mean net per trade ≤ 0; t-statistic < 2.0;
net is negative after removing its 5 best trades; it does not beat the 95th percentile of its
random control; for W1/W2, it is not in the top 3 of the 32 exhaustive anchors (otherwise the
clock was selected, not predicted).

An arm that passes development is run once on evaluation and **fails** if: base mean net ≤ 0; or
mean net < 50% of its development mean; or it fails at stress cost in both stages.

Arms that fail are reported in full. No arm is modified and re-run on the same stage.

## What this cannot show

~14 months per stage is roughly 300 trade dates; a true edge of $5 per MGC trade with a per-trade
SD of ~$60 needs ~580 trades for t = 2, so a passing arm here is a candidate for a prospective
shadow run, not a result. Hourly bars cannot resolve the 08:30 ET and fix-time effects; a
15-minute re-run on the same rules is a declared follow-up, not a tuning step.
