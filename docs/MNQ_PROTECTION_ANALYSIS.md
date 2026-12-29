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

## OCA pair mode: implemented behind a flag, tested with the fake broker

`RunnerRules::oca_pair` (default **off**, awaiting a decision) makes the runner place the stop
and the target together as one OCA group (`ocaGroup = "mnq:<session>:oca"`, `ocaType = 1`,
cancel-with-block; the adapter sends these fields). When one fills, IBKR cancels the other;
the runner no longer cancels the stop to send the target, so that cancel-to-replace interval
disappears.

What the fake broker simulates and the runner is tested to do (`paper_runner_tests`, 141 checks):

- entry fills -> stop (Stop) and target (Limit) both resting in the same group, sized to the
  position (same tick as the entry becomes terminal; the target is placed on the next tick);
- stop fill -> target cancelled by the group -> flat, nothing re-sent, not flagged;
- target fill -> stop cancelled by the group -> flat;
- **partial target fill** -> group cancels the stop -> runner places a new stop for the
  remainder in the same group; **partial stop fill** -> group cancels the target -> runner places
  a new target for the remainder under a new key;
- rejected stop -> halt ("protective stop rejected") + kill switch; rejected target -> halt;
- disconnect -> halt, nothing cancelled, both orders remain working at the broker;
- deadline flatten -> cancel both, wait until both are terminal, then market for the position;
  a fill in the race leaves no position and no flatten is sent;
- restart with both orders open at the broker -> adopted, neither re-sent.

## Verified IBKR behaviour vs assumptions in the tests

Verified (IBKR Campus / TWS API docs):

- OCA: orders sharing `ocaGroup` are one-cancels-all; `ocaType 1` cancels the rest "when one
  order or part of an order executes"; "with block" means only one order in the group is routed
  at a time (overfill protection). A partial execution also triggers cancellation of the rest.
- Bracket: children carry `parentId`, are inactive until the parent fills, are cancelled with
  the parent; whichever child fills first, IBKR cancels the other (it is an OCA group).
- A stop order is held by the broker and becomes a market order when triggered; the fill price
  is not guaranteed.

Assumptions in the fake broker (true by construction there, not tested against IBKR):

- that IBKR cancels the sibling on a partial fill exactly as documented (documents say "in
  whole or in part"; we cannot place orders to confirm);
- that the sibling cancellation arrives promptly at the engine (ours is immediate);
- that an order can be added to an existing `ocaGroup` after the first was sent (the runner
  does this when it replaces a partial fill's sibling);
- **unknown**: whether bracket children become active on a *partial* parent fill. IBKR says
  "when the parent fills" without addressing partials. This is why the runner does not use a
  parent-linked bracket: a children-after-entry structure needs its own test before arming.

## Remaining unprotected intervals (both modes)

1. Entry fill -> stop acknowledged at IBKR (short, but real).
2. OCA mode: target partially fills -> the group cancels the stop -> until the replacement stop
   is acknowledged, the remaining position has no stop (only the remaining target).
3. OCA mode: after a stop is rejected/cancelled the runner halts; the position is unprotected
   until an operator acts (a stop partial fill's remaining stop still works, so this is the
   rejected/cancelled case only).
4. Flatten: between the cancel requests and the market order being acknowledged.
5. Disconnect / process down: the resting broker orders survive, but the runner cannot resize,
   place replacements or flatten until it is back.
6. A gap through the stop: protection exists, price does not.


## Safe recovery across the scheduled Gateway restart (runner reconnect path)

`Runner` now treats a transport loss as a *suspended* state, not an operator kill: the kill
switch file is written only when reconciliation of the reconnected account fails.

- On `tick()` with the broker not ready, `on_disconnect()` marks the runner halted/disconnected
  (`disconnected() == true`, audit event `DISCONNECTED`) and clears phase/pending bookkeeping;
  it sends and cancels nothing and does not create the kill file.
- `recover_on_reconnect(snapshot, now, quote)` takes a **fresh, complete** snapshot obtained
  after reconnecting (`complete` and `executions_complete` both required) and reconciles it
  through `ExecutionEngine::reconcile`: recovered executions are booked first, broker positions
  are compared against the journal (managed + approved external), and open orders are adopted
  by their durable `clientKey`/orderRef.
- It then verifies, before resuming anything:
  * no journaled order is Quarantined, Submitting or Intent (state unknown -> halt, alert);
  * `reconciliation_required()` is false (an overfill/reversal needs an operator);
  * every broker open order equals its journaled order in type, side, quantity and stop price;
  * if a position is open, a working **stop** exists for the position, on the correct side, not
    larger than the position (larger could reverse it), and not a non-working journaled stop
    (a cancelled, rejected, filled-while-open or quarantined stop fails recovery);
  * if no stop was ever sent (an entry filled while disconnected), a protective stop is placed
    for the verified position - establishing protection is not a resend;
  * a working target (OCA mode) is adopted and checked the same way.
- On any failure: `recovery_failed() == true`, `halted()` stays true, the kill file is engaged
  and audit `RECOVERY_FAILED` is written; the failure is sticky - a later late acknowledgement
  does not clear it and `recover_on_reconnect` refuses further automatic attempts. Nothing is
  resent or replaced because a status is unknown.
- On success both runner and engine halt flags are cleared and the audit gets `RECOVERED`;
  calling it again with another clean snapshot after a later reconnect is idempotent.
- `recover(now)` (process restart, after the caller reconciled) now uses the same protection
  checks, so a restart with a cancelled or quarantined stop halts instead of reporting "open".

Fake-broker tests (`paper_runner_tests`, 200 checks total): stop fills during the disconnect
(booked from snapshot executions, flat, no resend); entry fill during the disconnect (stop
placed once, then no duplicate on the next tick); missing stop (quarantined, no replacement,
kill switch, late ack does not clear); cancelled stop (halt naming it, no target/resize);
late acknowledgement of an unacked entry (status updates, runner stays halted, no resend);
late-acked entry present in a fresh snapshot (adopted Acknowledged, resumes Entering, fill then
places the stop); repeated reconnect snapshots (no duplicates); incomplete execution history
(refused and alerted). `IbkrBroker::openOrder` now fills order type, limit/stop price and
ocaGroup into the snapshot so the same checks work against the live adapter (not exercised
with a real order: submissions remain disabled).


## Recovery guards (2026-12-29): no orders when disarmed/read-only, full stop coverage, operator halts

- **No submission when it cannot be made.** The one order recovery may send (a stop for a
  verified position whose entry filled while disconnected and has no journaled stop) is now
  attempted only when the config is armed and the broker session is not read-only. Otherwise
  recovery fails WITHOUT calling the broker, stays halted, writes the kill-file alert and
  reports: "recovery failed: the position has no protective stop and the runner is disarmed;
  no order was sent" (or "the broker session is read-only; no order was sent"). Independently,
  `PaperTrader::submit_qty` refuses every submission on a read-only broker, `ExecutionEngine::
  submit` and `::cancel` refuse on a read-only broker, and the runner's `request_cancel()` refuses
  to cancel anything when disarmed or read-only (halts with "cancel refused: ..."). Recovery
  itself never cancels or modifies an order.
- **Full remaining coverage is required.** A working protective stop must have
  `quantity - filled == |position|` after partial fills: a stop for less (e.g. position 2 after
  a second entry fill but a stop for 1) fails with "the protective stop covers only X of Y
  position; protection is incomplete and nothing was replaced"; a stop for more fails because it
  could reverse the position. Recovery also verifies the snapshot stop's contract (ticker), side,
  and exact stop price against the journal, and for OCA mode that stop and target share one
  non-empty OCA group. Any failure stays halted, writes the kill-file alert and sends nothing.
- **Kill switch and operator halts are never cleared by clean recovery.** A kill-switch file
  present at recovery makes it fail before reconciling ("kill switch is engaged; recovery does
  not clear it") and the file is left in place. `ExecutionEngine::kill()` now journals a
  distinct `exec_operator_halt` record and sets an `operator_halt()` flag; `reconcile()` clears
  a halt only when neither `reconciliation_required()` nor `operator_halt()` is set. Only
  `resume()` (which journals an operator resume record) clears the flag; replay restores the
  flag after an operator kill and clears it only on an operator resume record while still
  requiring a fresh reconcile. Recovery checks `engine.halted()` after reconcile and fails with
  the engine's reason (e.g. "engine is halted: operator halt").
- The journal's `exec_intent` record now carries `oca_group` as a 12th field (older 9/10/11-field
  records still parse), so an OCA pair's group survives a process restart and the snapshot can
  be compared with the journal after one.

Tests added (paper_runner_tests, **255 checks**): disarmed recovery with an entry filled during
disconnect and no stop (no submit/cancel, alert, reason names disarmed); read-only broker with
the same scenario (no submit attempted, alert, reason names read-only); partial stop coverage
refused after a second fill during disconnect; working-stop side, contract and stop-price
mismatches each refused; OCA matching pair adopted and mismatched OCA group refused; engaged
kill switch blocks recovery; operator `engine().kill()` blocks recovery and stays set; read-only
recovery with a verified stop adopts it but a deadline flatten cannot cancel (halts naming
read-only).
