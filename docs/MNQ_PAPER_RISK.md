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


## The $300 trigger against a one-breakout-per-day strategy

The arm takes at most one breakout a day and holds at most one contract. So the daily measure can
only move on that single trade, and the trigger can only ever bite on how that trade is handled.
It is **not** a cap on the trade: the stop is.

Assumptions for the examples: $2/point, 1 contract, commission assumed 5.00 USD round turn
(place-holder - check the actual commission schedule; it is not verified here).

- Clean stop: -50 pts = -100, fees 5 -> **-105**. Trigger not reached.
- Stop with 2 ticks of slippage: -50.5 pts = -101, fees -> **-106**.
- Gap 50 pts through the stop (filled at the next price): -100 pts = -200, fees -> **-205**.
- Gap 150 pts through the stop: -200 pts = -400, fees -> **-405**. The trigger would fire, but
  the position is already closed and there is no second entry to stop; the loss is what it is.
- Stop rejected or gateway down while a position is open: unrealised at the mark crosses -120;
  the flatten is allowed (reduce-only) and fills at -160 pts -> -320, fees -> **-325**. The
  trigger fires during the flatten and blocks new entries; the exit is not blocked.
- Restart with a recovered position and no working stop: unrealised loss is included at the
  order's mark, so the first order that would add risk is refused at -300 instead of opening a
  second exposure.
- Unrealised loss while open: with the stop resting at IBKR, unrealised cannot normally pass
  roughly -100; it can only run further if the stop is missing, rejected or gapped through. That
  is exactly the case the unrealised component exists for.

Consequences worth deciding on:

1. With one trade a day, a *daily* trigger of 300 (= 3 stops) will almost never fire on ordinary
   trading. Its real job is operational: a failed stop, a disconnect, a recovered position.
2. A daily limit resets at the trading-day key, so a -400 day does not stop tomorrow. If the
   intent is to stop after a bad patch, a multi-day (weekly) loss limit is the control that
   would do it; none is implemented.
3. A tighter 150 (1.5 stops) would trip on one gapped stop, at the cost of halting a day that
   might have been a single bad print. Keep 300 if the trigger is meant only as a backstop.

## Documented inputs (what we actually know about the arm's costs)

- Strategy stop: 50 index points = **$100 per contract** (Arms.hpp stop_points 50, $2/pt).
  Target 2R = 100 points; the flatten is at 15:09 CT. One breakout a day, one contract.
- Fees used by the older prop simulator (NOT a broker quote): commission 0.37 + exchange 0.25
  per contract per side = **$1.24 round turn**, slippage **1 tick** ($0.50). The receipt-time
  trial has no live fill yet, so these are placeholders until the IBKR fee schedule is checked.
- Slippage: one tick on entry and stop is the assumption; a stop becomes a market order and can
  slip more (examples above).

What happens when the loss threshold is crossed: the engine refuses any new risk-increasing
order ("daily loss limit"), the runner refuses the signal; exits, the protective stop and the
flatten are still allowed, and the runner's tick keeps managing the position. If the threshold
is crossed with a position open, nothing forces an exit beyond the resting stop and the 15:09 CT
flatten. The day resets at the next trading-day key.

## Recommendation (draft for the operator)

1. Keep quantity 1, one position, the 50-point stop and the 09:30-15:00 CT window. With a single
   trade a day the $300 trigger is an operational backstop, not a risk cap: the stop is.
2. Set `max_daily_loss = 300` only because the tool requires a positive value to arm; understand
   it as "stop everything after roughly three stop-outs or one operational failure". If a
   tighter trip is preferred, 150 (1.5 stops) is defensible; below 150 it would fire on a
   single gapped stop, which halts the day but protects nothing.
3. Add a multi-day loss limit before any arming: with one trade a day, a daily-only limit
   resets every session. Not implemented; smallest useful next piece.
4. Verify the real IBKR commission for MNQ before treating any net number as a cost estimate.
5. Do not arm until: the AAPL baseline question is settled, the OCA/bracket choice is made, and
   the market-data route (live quotes) is approved.
