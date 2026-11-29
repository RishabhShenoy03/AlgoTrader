# Exploratory overnight GC CRT experiment

This is a **new definition**, not the earlier 09:30/13:30 experiment. The
research data period has already been examined in other gold CRT experiments;
it is not a pristine holdout. This is an engineering and exploratory research
exercise, not a trading recommendation or a test of deployable profitability.

## Input and calendar

- GC December 2026, con_id 462941472, one contract; multiplier 100, tick 0.1.
- The extended-hours 15-minute IBKR TRADES export ending
  `2026-11-20T05:00:00Z`, SHA-256
  `6a713316dc93b4f4d1f0d52250491158b17333213b4aafb233f184a543574e6c`,
  is a new dataset, separate from the previous regular-hours exports.
  These details are reported by the data operator; verify the actual file.
- Prepare a UTC session schedule from independently verified GC exchange
  hours and holiday notices. Do not infer exchange hours from bars. Preserve
  URLs, retrieval dates, schedule, hash and every excluded date with reason.
- Include only sessions fully within the fixed collection window ending
  `2026-11-20T05:00:00Z`; drop bars from other sessions before running.
  An unknown or unverified session schedule cannot be silently assumed.
  A partial final session is excluded based on this fixed end time.
- This session schedule is a declared input, not a built-in exchange calendar.
  Verify expected 15-minute bars and report unexplained gaps. A missing bar
  during an open trade causes the simulation to fail closed.

## Rules, declared before this run

- Use the five successive four-hour offsets from the session open:
  `--buckets 0:240,240:240,480:240,720:240,960:240`. In a regular
  18:00–17:00 ET session these begin at 18:00, 22:00, 02:00, 06:00 and
  10:00. The three-hour 14:00–17:00 tail is not a four-hour candle.
- Pair only complete adjacent candles in the same declared session. Candle 1
  sets the range. Candle 2 must sweep exactly one boundary and close strictly
  inside both; skip double sweeps and boundary closes.
- Enter at the exact next 15-minute open, unless that open is at or beyond the
  stop or target. One position at a time, long or short. Stop at the swept
  extreme, target at the opposite range edge. No new entry after the cutoff.
- Maximum hold is 4 hours, counted as 16 consecutive observed 15-minute bars;
  do not enter if the full maximum hold would end after the declared session
  close. Stop wins same-bar stop/target ties; gap through a stop fills at the
  worse open. Apply adverse tick rounding to fills.
- Base cost: $2.50 per side and 2 bps slippage per side. Stress cost: $5 per
  side and 10 bps per side. These are assumptions, not broker quotes. Compare
  exactly these cases, without changing rules after observing results.
- Conservative research cutoff: `2026-11-20` ET; this is not a statement of
  IBKR's actual liquidation deadline. Do not hold into or after the cutoff.

Report session count, data completeness, eligible pairs, all skips, long and
short trades, exit reasons, cost decomposition and realised-only drawdown. The
notional used in the report is not account equity or margin. No roll, margin,
independent feed validation, or intratrade mark-to-market is modelled. A
positive result is exploratory and needs a genuinely later untouched sample.
