# Overnight gold CRT: preliminary review

This is a code and arithmetic review of the operator's report for commit
`e7f4bd4`; the raw bars, schedule and trade CSVs were not available to this
reviewer. Reported values have not been independently reproduced.

- The arithmetic reconciles: reported pre-slippage gross $11,380, minus
  $6,890 slippage and $195 fees, equals $4,295 base net. At stress, minus
  $32,470 slippage and $390 fees equals -$21,480. The $25,775 difference
  comprises $25,580 in slippage and $195 in fees.
- `skipped_close_outside` in that commit stays zero in both-direction mode,
  regardless of outside closes. The counter is corrected in the follow-up;
  the entry and exit decisions are unchanged. Re-run to recover the count and
  independently compare all trades, not just aggregate P&L.
- The reported 3.5 bps break-even estimate ignores adverse tick rounding and
  uses an approximate mean price. Calculate the actual threshold from each
  trade's reference prices, applying the code's adverse rounding on both
  fills and the stated fees. Report an interval at rounding discontinuities.
- The simulator assumes a fill at a touched target, and time exits at the
  last bar's close. It does not establish executable bid/ask, liquidity,
  latency, queue priority or whether a close can actually be filled.
  Slipped entry fills are checked against the target/stop only using the
  unslipped opening price. Count any entries for which the slipped fill is
  already at or beyond either level; investigate rather than treating such
  fills as validated.
- Settlement notices cited for Columbus and Veterans Day confirm normal
  settlement times, not independently the intraday GC opening/closing hours.
  The CME Globex holiday table omits these dates; retain the schedule as
  sourced, with the precise product-hours evidence and residual uncertainty.
- Fixed notional is not deposited capital, and realised-only drawdown is not
  intratrade or account drawdown. A prior-examined, 39-trade sample is
  exploratory. Equal long and short win counts do not establish that the
  apparent edge generalises or is direction-independent.

Sources: CME's [Columbus Day settlement notice](https://www.cmegroup.com/tools-information/holiday-calendar/files/2026/columbus-day-holiday-settlement-times-2026.pdf),
[Veterans Day settlement notice](https://www.cmegroup.com/tools-information/holiday-calendar/files/2026/veterans-day-holiday-settlement-times-2026.pdf),
and [Globex holiday table](https://www.cmegroup.com/trading-hours.html).
