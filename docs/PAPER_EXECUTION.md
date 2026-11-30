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
| Risk | notional, position, cash, one-order-per-instrument, halt flag | adds outstanding-order cap, per-instrument position cap, gross-exposure cap, trading-day realised-loss cap, kill switch (journal + file), stale-quote rejection, fail-closed on unknown state |
| Daily loss | cumulative since process start | keyed to the CME trading day, rebuilt from the journal, survives restarts |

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

## 4a. Trading day and daily-loss accounting

The daily-loss limit is keyed to the **CME trading day**: the America/New_York date on
which the session containing the instant opened. Sessions run 18:00 ET to 17:00 ET, so
01:00 ET on Tuesday belongs to Monday's trading day, and the limit resets when the clock
crosses 18:00 ET. The boundary comes from the system timezone database; if the tz database
is unavailable the engine throws rather than falling back to UTC (a UTC boundary would
silently shift by an hour twice a year).

Reconstruction, in order:

1. every `exec_fill` record carries its instant, so replay rebuilds the weighted-average
   book and the realised delta per fill;
2. each delta is attributed to `trading_day_key(fill_instant)`;
3. commissions are attributed to the trading day of *their execution's fill*, not to when
   the report arrived, so a delayed, reordered or corrected commission lands in the right
   day (a correction is applied as a delta, never summed twice);
4. a duplicate execution id is skipped during replay, exactly as it is live;
5. `exec_day` markers record each observed rollover with the day's realised figure.

A restart cannot reset the limit: the state is the journal. If a fill record is missing for
a quantity the status records claim, or a commission references an execution that is not in
the journal, replay quarantines the affected order and halts with
`accounting_incomplete` — the engine refuses to trade on numbers it cannot reconstruct.

## 5. What is NOT guaranteed

- **Not a proof of fills.** A submitted order is not a filled order; nothing here models
  queue position or book depth.
- **Ack timeout ≠ order dead.** The order may still be working at IBKR after quarantine.
  Quarantine means "a human must look", not "safe to resubmit".
- **Cancellation is a request.** `Cancelled` is recorded only on broker confirmation; an
  unconfirmed cancel also quarantines.
- **Daily loss measures realised P&L only** — open positions are not marked to market, so a
  deep unrealised loss does not trip this limit. Portfolio-level limits belong to the
  caller's risk gate.
- **The trading day follows CME gold's 18:00 ET session open**, which is right for GC. A
  different venue convention needs a different key function.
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

## 6a. Preview

`paper_smoke` is read-only by default and prints, before anything could be sent: masked
account, gateway, contract identity from the file *and* from the broker (con_id,
multiplier, min tick, timezone), limit-price tick alignment, delayed bid/ask and the
distance from mid, notional computed as price x quantity x multiplier, the engine's
projected position and gross exposure, the trading day and realised P&L, journal path,
kill-switch state and reconciliation status. It exits non-zero when any check fails and
names the reason. It never substitutes a default for missing information: no quote, an
unresolved contract or a metadata mismatch blocks the preview.

## 7. First controlled paper-order test — procedure (NOT YET RUN)

Prerequisites, all of which must be true:

1. IB Gateway paper running and logged in (`ss -tlnp | grep 4002`).
2. A `DU` paper account, explicitly allowlisted for this run.
3. **The account is flat with no open orders.** As of 2026-11-30 it is *not*: a position in
   con_id 265598 is held. Reconciliation will halt on it, which is the intended behaviour —
   flatten it in TWS first, because this pipeline never adopts or closes unexplained state.
4. `cmake --build --preset ibkr -j2` with `LD_LIBRARY_PATH` exported, producing
   `build/ibkr/paper_smoke`.
5. A fresh journal path. A used journal is replayed, and any unresolved order halts the run.
6. A limit price that is a whole number of ticks and chosen from a fresh quote — there is no
   default. A far-below-market limit reduces but does not eliminate the chance of a fill:
   price can move through any level.
7. Explicit human authorization for this specific run.

Step 0 — preview (read-only, sends nothing; exits 0 when it would permit the order):

```sh
export LD_LIBRARY_PATH=/home/rish/.local/share/algotrader/build-deps/usr/lib/aarch64-linux-gnu
cd ~/Desktop/projects/AlgoTrader
./build/ibkr/paper_smoke \
  --instruments results/gc-quote-observations/gc-2027-02.inst.csv \
  --account DU******** --allow-list DU******** --port 4002 --client-id 93 \
  --limit-price <tick-aligned price from the preview's quote> \
  --max-notional 500000
```

Step 1 — armed run (only after the preview passes and you authorize it):

```sh
./build/ibkr/paper_smoke \
  --instruments results/gc-quote-observations/gc-2027-02.inst.csv \
  --account DU******** --allow-list DU******** --port 4002 --client-id 93 \
  --limit-price <same price> --max-notional 500000 \
  --journal results/paper-smoke/run-$(date -u +%Y%m%dT%H%M%SZ).journal \
  --execute --enable-orders yes --confirm-account DU********
```

Expected evidence: the preview block, then `submit result submitted`, then an
acknowledgement state, a cancel, a terminal `RESULT` line, and `final reconcile clean`. Any
`quarantined` or `submitting` result means: stop, look in TWS, do not rerun with the same
journal.

## 8. Kill switch

`engine.kill("reason")` journals `exec_kill` and blocks every new submission; replay
restores it after a restart. An optional kill file (`kill_file` constructor argument) makes
it operable without code: if the file exists at startup, the engine is halted. The smoke
driver does not read a kill file — it is a short, watched run.
