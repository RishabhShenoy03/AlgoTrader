# MNQ receipt-time paper experiment — rules v2 (FROZEN)

Frozen 2026-12-28, before any forward evaluation, and before any order was sent. Entry rules are
identical to v1; the two changes are protective: the stop rests at the broker, and a broker
overfill is booked in full and flagged instead of being refused. Code: `include/PaperRunner.hpp`.

## Entry (unchanged from v1)

At the instant the delayed bar is received: quote live (market data type 1), two-sided, age
<= 10 s proposed, spread <= 2 ticks, touch within 15 points of the breakout level, inside the
entry window (09:30-15:00 CT, exchange time, DST-aware). Limit at the touch, quantity 1. If not
filled within 60 s, cancel the remainder; a partial fill stands. A delayed or stale quote skips
the signal entirely.

## Protection (changed)

Once the entry is terminal with a position, a **stop order rests at the broker** (IBKR "STP")
at entry_price -/+ 50 points for exactly |position|. It survives this process exiting. After a
restart the stop the broker still reports is adopted, not duplicated; if the broker does not
report it working, the runner halts rather than silently replace it.

## Target (changed mechanism)

A live quote touching 2R cancels the stop, waits for the stop to be terminal, then sends a
limit at the target for whatever position is left. If the stop filled in that race there is no
position and no target order is sent.

## Flatten

At the deadline (15:09 CT, or one minute before an early close) cancel the stop the same way,
then send a market reduce-only order for the whole position. Retried once under a new key if
rejected, then HALT.

## Safety

- One exit at a time; every exit sized from the position at submission and never larger; a
  reduce-only fill that opens or reverses a position is flagged.
- An overfill is **booked in full** (the ledger must match the broker), flagged for
  reconciliation, and blocks automated orders until an operator acknowledges it and resumes.
  A local guard cannot undo a broker fill.
- A halt, including the kill file, blocks new entries only; protective exits and the flatten
  still run.
- Unprotected windows: entry fill to stop acknowledgement; stop cancel to replacement
  acknowledgement; and anything needing the runner (target, flatten) while it is down.

Parameters are proposed in `docs/MNQ_PAPER_RISK.md` and remain at 0 in the committed config.
