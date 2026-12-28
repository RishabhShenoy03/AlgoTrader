# MNQ receipt-time trial — proposed risk settings and how the daily loss is calculated

Status: proposed for operator review. The committed config leaves every limit at 0 and
`armed = no`; 0 means "not authorised", never "unlimited".

## Values and why

| setting | proposed | rationale |
| --- | --- | --- |
| quantity | 1 MNQ | smallest tradeable unit; $2 per index point. One contract keeps every loss figure directly checkable against fills. |
| max_position_contracts | 1 | the arm is a single breakout, one position a day; a second contract has no rule behind it. The engine also counts working orders in the projection, so two exits cannot stack into a reversal. |
| max_order_notional | 70,000 USD | 1 MNQ at ~28,500 points is ~57,000 USD. 70,000 leaves ~20% headroom for a higher index level; a second contract (~114,000) cannot pass. |
| max_daily_loss | 300 USD | one stop is 50 pts x $2 = $100. 300 is three full stop-outs including costs — a level at which the day is clearly wrong, not a number chosen to pass. |
| stale_cutoff_s | 5 s | a live streaming quote updates sub-second; 5 s tolerates a quiet book but refuses a price that is no longer the market. Delayed data never passes this rule at all. |
| max_spread_ticks | 2 (0.50 pts) | MNQ RTH normally trades 1 tick wide; 2 ticks allows brief widening, anything wider is not a price to cross for a signal already minutes old. |
| max_entry_points | 15 pts ($30) | distance from the breakout level to the touch at the instant the delayed signal arrives. Beyond it the entry is a chase, and the retrospective result (entered at the level) does not describe it. |
| entry_timeout_s | 60 s | the limit rests at the touch; a 1-minute bar's signal that has not traded within a minute is stale. |
| entry window | 09:30–15:00 CT | entries after the 08:30–09:30 CT range, and none in the last nine minutes before the 15:09 CT flatten. Exchange time, DST-aware; a fixed UTC window is an hour wrong in half the year. |
| kill file | present = halt | `KILL` file blocks new entries; protective exits and the flatten still run. |

## How the daily loss is calculated

`daily_loss_measure = realized_today + (include_unrealized ? unrealized_at(order mark) : 0)`

- **Realised**: fills of the current trading day, `gross - fees`. Commissions are attributed to
  the execution's day; a commission that arrives late (after the fill or after a restart) is
  applied as a delta to that day, and a commission that arrives before its execution is held
  until the fill and then attributed to the fill's day. `trading_day_key` is the session date.
- **Unrealised**: `(price - average) x position x multiplier` at the **order's mark**, the price
  the candidate order carries. It is included only when `include_unrealized_in_daily_loss` is on
  (the runner's limits set it; the old default was realised-only, which let a losing open
  position pass the gate). A short with a loss is a positive quantity times a negative
  difference, so the sign works either way. An open *profit* offsets the measure, which is why
  the gate is checked before every risk-increasing order, not once a day.
- **Marks**: the price comes from the order's own mark and is checked by the price policy before
  any gate runs. A delayed, frozen or stale mark refuses a new order (a reduce-only order is
  exempt so a halt or bad feed cannot trap a position). So the daily gate can never be fed with
  a phantom current price for an entry; if there is no acceptable mark, there is no order.
- **Not netted with other days**: the measure resets on the trading day key; yesterday's profits
  do not buy room today.

## What the 300 is and is not

It is a **trigger**, not a ceiling. It stops new automated orders when the measure reaches it;
it cannot bound what an open position loses. A gap through the stop, a market flatten, slippage,
a rejected or late exit, or a disconnect all can take the day past 300. The fill is whatever the
broker reports, the ledger books it in full, and an overfill or a reversed position halts the
runner and requires reconciliation. The only true maximum loss is the position's exposure, which
is why the position is one contract and the stop rests at the broker.

## Known holes in the protection

- Between entry fill and the stop order being acknowledged the position is unprotected.
- Between cancelling the stop and the target or flatten being acknowledged it is unprotected
  (the cancel round-trip). If the stop fills in that race, no replacement is sent.
- The target and the flatten need this process alive; only the resting stop does not.
- The broker-held stop rests with the broker for the session; if the gateway drops, it stays
  working at the broker, but the runner cannot report or flatten until it reconnects.
