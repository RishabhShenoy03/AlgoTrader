# Partial-entry window, broker protection and what IBKR actually guarantees

## The window with the proposed quantity

The trial trades **one contract**. A single-contract order cannot fill partially: either it fills
or it does not, so with quantity 1 there is no "one filled, one working" state at all. The
window that exists for quantity 1 is between the fill being reported to this process and the
stop order being acknowledged by IBKR.

For quantity > 1 (not proposed) the window was real: before the v2.1 change the runner waited
for the entry order to be terminal before placing any stop, so the first contract could sit
unprotected for up to `entry_timeout_s` while the remainder of the entry worked.

## What the runner does now

- On any fill while the entry is still working, a stop for the **filled quantity** is sent on
  the next tick (same tick as the fill is seen). It is replaced, sized to the whole position,
  once the entry is terminal or when a further fill makes the stop too small; the replacement
  waits for the old stop to be terminal, and a cancel in flight (`CancelPending`) still counts
  as working.
- With quantity 1 the first-stop path is the same as before: fill seen, stop sent immediately.
- Tests: partial fill 1 of 2 -> one-lot stop placed while the entry still works; second fill ->
  stop cancelled and replaced by a two-lot stop under a new key. (paper_runner_tests.)

## Broker-side alternatives (verified from IBKR's documentation)

- **OCA group**: orders sharing `ocaGroup` are one-cancels-all; `ocaType 1` cancels the others
  when one fills, "with block" (only one order routed at a time, overfill protection). IBKR's
  own bracket children use an OCA group.
- **Bracket**: parent order plus two children carrying `parentId`. Children are inactive until
  the parent fills; if the parent is cancelled they are cancelled; "when the parent fills, the
  children become active". IBKR notes children can themselves fill in parts.
- **Stop orders**: a stop is held by IBKR and triggered by a trade at the stop price; it then
  becomes a market order. Price is not guaranteed - a gap fills through the stop.
- The adapter now carries `Order::oca_group` and sends `ocaGroup` with `ocaType = 1` (verified
  compile + fake-broker field, not tested against the live API). Bracket `parentId` is not
  implemented.

## What remains unknown / not implemented

- Whether children of a bracket become active on a **partial** parent fill, or only on a full
  fill. IBKR's text says "when the parent fills" without addressing partial fills; I did not
  find an official statement and could not test it with orders disabled.
- The runner does not place stop+target as an OCA pair or a bracket yet; it still cancels the
  stop before sending the target. That cancel-to-replace interval stays unprotected.
- If the gateway is down the broker-held stop stays working (this is the point of it), but the
  runner cannot report, resize or flatten until it reconnects.

## Unprotected intervals, stated plainly

1. Fill reported -> stop acknowledged (one poll plus IBKR round-trip; longer on a slow link).
2. Stop cancel requested -> target or flatten acknowledged. If the stop fills in that race the
   position closes and no replacement is sent (tested).
3. Everything that needs this process: target selection, the timed flatten, resizing a stop
   after a second fill. Only the resting stop survives this process.
4. A rejected or cancelled stop with an open position halts the runner; the position is then
   unprotected until an operator acts.
