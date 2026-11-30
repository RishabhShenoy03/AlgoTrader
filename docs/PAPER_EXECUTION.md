# Paper execution pipeline

A paper-only order lifecycle that survives restarts, refuses to guess, and blocks itself
when it cannot prove the account's state. It is independent of the CRT strategy: nothing
here reads or changes strategy parameters, and no strategy can enable it.

## 1. Architecture

```
Strategy ──intent──┐
                   ▼
            ┌──────────────┐   journal (checksummed, fsync)    ┌───────────────┐
            │ExecutionEngine│────────────────────────────────▶│ EventJournal  │
            └──────┬───────┘◀────replay on start──────────────└───────────────┘
                   │ submit / cancel / callbacks
                   ▼
            ┌──────────────┐        ┌──────────────┐
            │  Broker      │───────▶│ IbkrBroker   │  (IBKR SDK, DU paper account)
            │  (interface) │        └──────────────┘
            └──────┬───────┘        ┌──────────────┐
                   └───────────────▶│  BrokerSim   │  (deterministic tests)
                                    └──────────────┘
```

Reused, not duplicated: `Broker`/`BrokerCallbacks`, `IbkrBroker` (connection, contract
resolution, `managedAccounts` verification, `orderStatus`/`execDetails`/commission
mapping), `EventJournal` (exclusive lock, checksum per record, `fdatasync` per append),
`BrokerSim`, `Portfolio`/`FillProcessor`, and the CLI's existing account/read-only gates.

## 2. What already existed, and what this adds

| Area | Before | Now |
| --- | --- | --- |
| Order submit/cancel | `IbkrBroker::submit/cancel`, `OrderManager` (in-process) | unchanged, wrapped by a durable lifecycle |
| Idempotency | in-memory `client_key` set, lost on restart | journaled `client_key`, enforced forever; duplicate refused in every state |
| Acknowledgement | `orderStatus` mapped to `OrderStatus` | plus an ack timeout → `Quarantined`, never a silent wait |
| Partial fills | cumulative quantity tracked | quantity booked from executions only (`orderStatus` is a cross-check, so no double count) |
| Restart | `TradingApp` *refuses* a non-empty journal | replay → quarantine → reconcile → adopt, with no resubmission |
| Reconciliation | flat-account requirement only | open orders and positions compared with the journal; any unexplained difference fails closed |
| Position tracking | `Portfolio` within one process | rebuilt from journaled fills (weighted average, realised P&L) |
| Paper/live separation | `paper_account` string + `DU` prefix check | exact allowlist, all entries must be paper ids, live ids rejected at construction |
| Risk | notional, position, cash, one-order-per-instrument, halt flag | adds outstanding-order cap, per-instrument position cap, gross-exposure cap, daily realised-loss cap, kill switch (journal + file), stale-quote rejection, fail-closed on unknown state |

## 3. States

`Intent → Submitting → Acknowledged → PartiallyFilled → Filled`, with `CancelPending →
Cancelled`, `Rejected`, and `Quarantined`. Only `Filled`, `Cancelled` and `Rejected` are
terminal. `Quarantined` is deliberately not: it means *the state is unknown*, and it keeps
the engine unhealthy until a human resolves it.

## 4. What is guaranteed

1. **One submission per client key, ever.** A key that exists in the journal in any state is
   refused (`Duplicate`). This survives restarts because the key is on disk before submit.
2. **No automatic retry of an unknown submission.** If `broker.submit()` throws, or no
   acknowledgement arrives within `ack_timeout_s`, the order becomes `Quarantined` and the
   engine halts. It is never resent.
3. **Durability before action.** `Intent` is journaled before the broker call; every status
   change is journaled before it is applied. A crash loses nothing that was acted on.
4. **Fail-closed reconciliation.** At startup the engine is halted. It only clears after a
   complete snapshot whose open orders and positions match the journal exactly. An external
   order, or a position the journal cannot explain, halts it and throws.
5. **Paper-only by construction.** The account must be on an explicit allowlist and start
   with `DU`; an allowlist containing a live id is a configuration error.
6. **Limits before submission.** Outstanding-order cap, max order notional, per-instrument
   position cap, gross exposure, daily realised loss, stale quote, and the optional
   portfolio gate are all evaluated before anything is journaled or sent.
   `block_reason()` names the one that refused.

## 5. What is NOT guaranteed

- **Not a proof of fills.** A submitted order is not a filled order; nothing here models
  queue position or book depth.
- **Ack timeout ≠ order dead.** The order may still be working at IBKR after quarantine.
  Quarantine means "a human must look", not "safe to resubmit".
- **Cancellation is a request.** `Cancelled` is recorded only on broker confirmation; an
  unconfirmed cancel also quarantines.
- **Daily loss is cumulative since the last `resume()`/restart**, not a calendar-day reset.
  Callers that need a trading-day boundary must restart the engine or extend it.
- **Notional uses the limit price (or the reference price for market orders)** — it is an
  estimate, not a margin calculation. IBKR's own risk checks can still reject.
- **Journal, not a database.** One file per session stream, exclusive lock, single writer.
  It is append-only and human-readable, not queryable, and not replicated.
- **Snapshot gaps are not proof.** An order that silently disappears between snapshots is
  only noticed when IBKR reports a terminal status; reconciliation trusts the executions.
- **Commission reports may precede their execution.** They are recorded and attributed when
  the execution arrives; an orphan commission is visible in the journal, not fatal.
- **No order amendment.** Changing an order means cancel + new key; the engine has no
  modify path.

## 6. Testing

`tests/execution_tests.cpp` runs a scripted in-process broker — no sockets, no IBKR, no
orders. Covered: full fill with commission, partial fills and weighted average, rejection
(and that a rejected key cannot be reused), cancellation round trip, duplicate submission,
missing acknowledgement, submit exception with unknown outcome, restart quarantine →
reconcile → adopt → late fill, external order, position mismatch, outstanding cap, notional
cap, stale quote, portfolio gate, daily loss limit, kill switch, paper/live account
isolation, and journal replay of a filled order.

## 7. First controlled paper-order test — procedure (NOT YET RUN)

Prerequisites, all of which must be true:

1. IB Gateway paper is running and logged in (`ss -tlnp | grep 4002`).
2. The account is a `DU` paper account, explicitly allowlisted for this run.
3. The account is **flat with no open orders** — check in TWS first; the driver refuses
   otherwise, and reconciliation will halt on anything it cannot explain.
4. A `paper_smoke` binary built from the `ibkr` preset:
   `cmake --build --preset ibkr -j2` (with the `LD_LIBRARY_PATH` export).
5. A fresh journal path (a used journal is replayed, and an unresolved order halts the run).
6. A limit price **far from the market** (e.g. 10% below the bid) so the order rests and is
   cancelled rather than filled. Never a market order.
7. Explicit human authorization for this specific run.

Step 0 — dry run (sends nothing, prints the plan and exits 0):

```sh
export LD_LIBRARY_PATH=/home/rish/.local/share/algotrader/build-deps/usr/lib/aarch64-linux-gnu
./build/ibkr/paper_smoke \
  --instruments results/crt-gold/gc-2026-12.inst.csv \
  --account DU******** --port 4002 --limit-price 3400 \
  --journal results/paper-smoke/dryrun.journal
```

Step 1 — the real run (one contract, one order, one cancel):

```sh
./build/ibkr/paper_smoke \
  --instruments results/crt-gold/gc-2026-12.inst.csv \
  --account DU******** --allow-list DU******** --port 4002 \
  --limit-price 3400 --max-notional 50000 \
  --journal results/paper-smoke/run-$(date -u +%Y%m%dT%H%M%SZ).journal \
  --execute --enable-orders yes --confirm-account DU********
```

What the run must show, in order: `[1/7] connect`, `[2/7] account`, `[3/7] reconcile`
without HALTED, `[4/7] risk` with the notional under the cap, `[5/7] submit`,
`[6/7] acknowledgement` reaching `acknowledged` (or a terminal state), `[7/7] cancel`
reaching `cancelled`, and a `RESULT` line naming the terminal state. Then verify in TWS
that the order is gone, and confirm the journal contains exactly one intent and one
terminal status.

Do **not** rerun with the same journal if the RESULT is `quarantined` or `submitting`:
reconcile the order in TWS first. That is the whole point of the quarantine.

## 8. Kill switch

`engine.kill("reason")` journals `exec_kill` and blocks every new submission; replay
restores it after a restart. An optional kill file (`kill_file` constructor argument) makes
it operable without code: if the file exists at startup, the engine is halted. The smoke
driver does not read a kill file — it is a short, watched run.
