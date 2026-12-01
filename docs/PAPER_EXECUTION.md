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

The daily-loss limit is keyed to the **CME trade date**: the America/New_York calendar date
the session containing the instant is booked to. Sessions run 18:00 ET to 17:00 ET, and the
exchange books a session that opens at 18:00 ET to the *following* calendar day, so 01:00 ET
and 12:38 ET on a Tuesday are both trade date Tuesday, while 18:00 ET Tuesday is already
Wednesday. The limit resets when the clock crosses 18:00 ET. The boundary comes from the
system timezone database; if the tz database is unavailable the engine throws rather than
falling back to UTC (a UTC boundary would silently shift by an hour twice a year).

The key must be the trade date, not the date the session opened: the latter names a Sunday
for a Monday afternoon, which is not a date any exchange or broker statement uses, and it
puts every reported daily figure one day behind CME's own.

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

## 4b. External positions: managed, external, unknown

A broker account can hold things the algorithm never opened. Forcing the whole account to be
flat made the engine unusable next to a normal portfolio, so there are now three categories:

- **Managed** - attributable to the journal (fills this engine booked).
- **External** - present at the broker, explicitly approved by an operator in a durable
  baseline file. The engine measures these holdings for risk and *never* trades them.
- **Unknown** - everything else. Still fatal: reconciliation halts.

The engine cannot see a difference between "approved external" and "managed" from broker
data alone; the distinction exists only because a human wrote it down. That is why the
baseline is a file with a checksum, not a flag.

### Approval workflow

```sh
# 1. Preview (read-only; connects, observes, prices, writes a proposal - approves nothing)
./build/ibkr/paper_baseline --account DU... --instruments instruments/aapl.inst.csv --port 4002

# 2. Review the proposal file it prints, then, deliberately:
./build/ibkr/paper_baseline --account DU... --approve \
    --from results/paper-baseline/proposal-XXXXXXXX-<ts>.txt \
    --note "manual AAPL holding, not strategy inventory" --confirm-account DU...
```

`--approve` never connects to IBKR: it reads the proposal, verifies its checksum, stamps the
approval time and note, and writes the baseline atomically. The default path is
`~/.local/share/algotrader/external-baselines/<fingerprint>.baseline`, outside the repo.

Each holding records ticker, con_id, symbol, security type, exchange, currency, multiplier,
**signed** quantity, a mark price with its provenance (`quote`, `close`, `operator`) and
timestamps. The account appears as a masked label plus a fingerprint - never the id itself.

### What reconciliation now checks

For every contract in the union of (journal book, baseline, broker positions):

    broker quantity == managed + approved external

Any other outcome halts with a message naming the ticker and all three numbers. Specifically:

- an external holding whose quantity changed → halt (someone traded it);
- an approved holding that vanished → halt;
- a position in neither the book nor the baseline → halt (unknown);
- baseline metadata (con_id, multiplier, currency) disagreeing with the broker → halt;
- a baseline whose checksum, account fingerprint, duplicate records or approval age fail →
  the run never starts;
- an incomplete snapshot, or one with unmappable positions → halt.

A restart does not inherit the previous process's "reconciled" state: replay applies kill
records but never a resume record, so every process reconciles before it can submit.

### Risk accounting

Two separate ceilings, because they answer different questions:

- `max_gross_notional` - strategy-owned exposure only (the book).
- `max_account_gross_notional` - strategy + approved external, marked at the baseline price.

Position caps apply to **managed** quantity: external size never satisfies a strategy position
limit, and cannot be used to net one down. An order that would put the strategy on the
opposite side of an approved external holding in the same contract is blocked: at the broker
the two would net and the human's holding would quietly finance the strategy's position.

Where exposure cannot be computed (no mark price, no baseline entry, no snapshot cash) the
engine blocks and says which input is missing. Futures margin stays a local assumption in the
instrument file - it is never presented as broker-verified margin.

## 4c. Prices: source, age and uncertainty

Every price carries a source, and the source decides what it may be used for.

- **live** - broker streaming top-of-book, usable for 60s.
- **delayed** - broker delayed feed; usable for 16 minutes total (15-minute nominal lag plus a
  minute of grace) and widened by 25 bps of uncertainty, because the lag is not contractual.
- **close** - last daily bar; usable for 5 days to *measure* a holding, never to price a new
  order.
- **operator** - typed by a human with a timestamp; usable for a day to measure, never to
  price a new order.
- **missing** - blocks.

A close or an operator mark cannot price a new order: sizing a trade from a day-old close is
exactly the silent assumption the type exists to prevent (`allow_non_live_order_price` exists
for tests and is off by default). External positions are marked from the baseline and their
exposure is **widened** by the source's uncertainty before it consumes
`max_account_gross_notional`, so a stale close cannot understate the account's risk. A mark
older than `max_external_mark_age_s` (7 days) or outside its source window makes the baseline
unreconcilable, and the engine halts rather than trade on a guess.

There is no currency conversion: instruments must be in the account currency, enforced by the
contract gate, so a non-USD instrument is refused rather than converted at an assumed rate.

## 4d. Partial fills and cancellation

Quantity is booked from **execution reports only**. The cumulative `filled` on an order
status is a cross-check, never a booking: applying both would count a fill twice.

- **Fill before acknowledgement.** An execution that overtakes the status proves the order is
  working, so it leaves `PartiallyFilled` and the acknowledgement budget stops applying. A
  silent submit whose execution never arrives is what the budget is for.
- **Fill between acknowledgement and the cancel request** is ordinary: the order is
  `PartiallyFilled`, the cancel moves it to `CancelPending`, and the filled quantity is kept.
- **Fill while the cancel is pending** raises the filled quantity and leaves the state
  `CancelPending`. The cancel budget is measured from the **instant the cancel was requested**,
  not from the order's last update, so a stream of late fills cannot indefinitely extend an
  unconfirmed cancellation.
- **A late execution after `Cancelled`** (a fill that raced the cancel) raises the filled
  quantity and keeps the order terminal. It must not reopen the order as working: a settled
  order that still counts as outstanding would hold an order slot for ever. If the remainder
  really did fill, the order becomes `Filled`.
- **Terminal means confirmed for the remainder.** `Cancelled` from the broker is what makes
  the unfilled quantity dead; the engine waits for it and the smoke tool waits for it inside
  its `--seconds` window. `cancel_requested_s` is journaled with the status record, so a
  restart resumes the same budget instead of restarting it.
- **Commissions** are attributed to the trading day of the execution they belong to and are
  applied as deltas, so a correction lands in the right day and never double counts. The
  per-order `commission` is a derived figure and is rebuilt from the journal on replay.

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
- **The trading day follows the CME 18:00 ET session boundary** (18:00 ET to 17:00 ET, trade
  date = the closing calendar day), which is right for GC and for NYMEX crude. A venue with
  different hours or a different trade-date convention needs a different key function; the
  weekend gap (Friday 17:00 ET to Sunday 18:00 ET) has no trade date at all, so nothing is
  attributed inside it.
- **The external baseline is only as good as its last approval.** It records what an operator
  observed; it is not a live feed. A holding changed after approval halts the engine rather
  than being absorbed.
- **External exposure is marked, not traded.** The baseline price can be a daily close; it is
  labelled, and it is only used to measure, never to size an order's own price.
- **Notional uses the limit price (or the reference price for market orders)** — it is an
  estimate, not a margin calculation. IBKR's own risk checks can still reject.
- **Journal, not a database.** One file per session stream, exclusive lock, single writer.
  It is append-only and human-readable, not queryable, and not replicated.
- **Snapshot gaps are not proof.** An order that silently disappears between snapshots is
  only noticed when IBKR reports a terminal status; reconciliation trusts the executions.
- **Recovered executions are bounded by the broker's history window.** Reconciliation
  requests the broker's executions (`reqExecutions`, filtered to this client and account)
  and requires the `execDetailsEnd` marker before it will use the snapshot; an empty list
  without that marker is refused, because an outage that outran the history would look
  exactly like a quiet day. But the window itself is not ours to widen: per IBKR's TWS API
  documentation, "only those executions occurring since midnight for that particular
  account will be delivered", TWS can be set to show up to 7 days of trades while
  "IB Gateway is limited to only executions from the current trading day since midnight"
  (https://www.interactivebrokers.com/docs/tws-api/doc/order-management/execution-details).
  This deployment runs IB Gateway, so a fill that happened **before the gateway's current
  trading day** cannot be recovered through the API at all. Such an outage still halts:
  the order is quarantined for manual review against TWS, positions/executions/cash will
  not agree, and no amount of retrying will produce the missing execution. Widening the
  window needs TWS instead of Gateway, and is a deliberate operational change, not a flag.
- **An execution that matches no journaled order is fatal, not adopted.** It is reported by
  `execId` and broker order id, the engine halts, and reconciliation stays refused until a
  human resolves it - the same treatment an external order already gets. Matching uses, in
  order, the durable `orderRef`/`client_key`, the broker order id journaled for this
  session, then the in-session local id; broker order ids are not stable across a gateway
  restart, which is why the ref is tried first.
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
isolation, and journal replay of a filled order. Execution recovery is covered separately:
a fill that lands while the process is down is booked from the broker's execution list, a
repeated `execId` books once (including across a second reconcile), an execution for no
journaled order halts, a partial fill with the order no longer working stays quarantined,
an over-size execution is refused, a snapshot without `execDetailsEnd` is refused, and a
commission that arrives before its execution is attributed once (and corrected, not added).
`tests/ibkr_adapter_tests.cpp` drives the real SDK over a loopback fake TWS: it sees the
`reqExecutions` request, decodes the execution it answers with (exec id, orderRef, price,
side, conId) and the commission that travels with it, and asserts that a fill's snapshot is
usable only once the end marker has arrived — all without sending a `placeOrder`.

## 6a. Preview

`paper_smoke` is read-only by default and prints, before anything could be sent: masked
account, gateway, contract identity from the file *and* from the broker (con_id,
multiplier, min tick, timezone), limit-price tick alignment, delayed bid/ask and the
distance from mid, notional computed as price x quantity x multiplier, the engine's
projected position and gross exposure, the trading day and realised P&L, journal path,
kill-switch state and reconciliation status. It exits non-zero when any check fails and
names the reason. It never substitutes a default for missing information: no quote, an
unresolved contract or a metadata mismatch blocks the preview.

## 7. First controlled paper-order test (RUN 2026-12-01: cancel round trip, no fill)

**Result.** Executed once with explicit operator authorization, on `feat/paper-execution`
plus the quote-access fix: BUY 1 MCL Feb-2027 (con_id 666754640) at a limit 3.13% below mid,
cancellation requested on acknowledgement. Terminal state `cancelled`, `filled 0`, no
commission, no rejection; exit 0 and a clean post-run reconcile. Evidence:
`results/paper-smoke/smoke-20261201T021156Z.journal` (statuses Submitting → Acknowledged →
CancelPending → Cancelled). An earlier armed attempt was blocked before anything was sent by
a price-gate defect (an order-capable session could not request a quote); its journal,
`results/paper-smoke/smoke-20261201T015115Z.journal`, is kept as evidence of the blocker.
This proves the order lifecycle and its gates on a real paper account — **not** any strategy:
no signal produced it and no fill priced anything.

Instrument: **MCL February 2027** (Micro WTI Crude, NYMEX, con_id 666754640, multiplier 100,
tick 0.01, expiry 2027-01-19). One contract at ~83.05 is **~$8,305 notional** - 44x smaller
than the one-lot GC proposal (~$370k), and the smallest tradable exposure available on this
login that also has usable market data.

Prerequisites:

1. IB Gateway paper running on 4002 (`ss -tlnp | grep 4002`).
2. Paper account allowlisted, and its id passed as `--confirm-account` for any armed run.
3. **An approved external baseline for the existing AAPL holding** - without it,
   reconciliation halts on the unexplained position. `paper_baseline --preview` writes the
   proposal; `--approve` is a separate, offline, deliberate step.
4. `cmake --build --preset ibkr -j2` with `LD_LIBRARY_PATH` exported.
5. A fresh journal path per run.
6. A limit price that is a whole number of ticks, chosen from the preview's quote. There is no
   default. A far-from-market limit reduces, but does not remove, the chance of a fill.
7. Explicit human authorization for the armed run.

Step 0 - preview (read-only, sends nothing, exits 0 when it would permit the order):

```sh
export LD_LIBRARY_PATH=/home/rish/.local/share/algotrader/build-deps/usr/lib/aarch64-linux-gnu
cd ~/Desktop/projects/AlgoTrader
./build/ibkr/paper_smoke \
  --instruments instruments/aapl.inst.csv,instruments/mcl-2027-02.inst.csv --symbol MCL \
  --account DU******** --allow-list DU******** --port 4002 --client-id 93 \
  --limit-price <tick-aligned price below the bid> \
  --max-notional 20000 --max-account-gross 50000 \
  --journal results/paper-smoke/preview-$(date -u +%Y%m%dT%H%M%SZ).journal
```

Step 1 - armed run (only after the preview passes and the user authorizes it):

```sh
./build/ibkr/paper_smoke \
  --instruments instruments/aapl.inst.csv,instruments/mcl-2027-02.inst.csv --symbol MCL \
  --account DU******** --allow-list DU******** --port 4002 --client-id 93 \
  --limit-price <same price> --max-notional 20000 --max-account-gross 50000 \
  --journal results/paper-smoke/run-$(date -u +%Y%m%dT%H%M%SZ).journal \
  --execute --enable-orders yes --confirm-account DU********
```

Evidence expected: `submit result submitted`, an acknowledgement, a cancel request (a cancel
request is not proof - the run waits for a terminal broker state), a `RESULT` line with the
final status and fill quantity, and `final reconcile clean`. `quarantined` or `submitting` at
the end means: stop, look in TWS, do not rerun on the same journal.

**If it fills** (partly or fully) the position is identified by the client key and the
journal record that produced it; it is monitored only by reconciliation. Closing it requires a
separate authorization - `paper_smoke` has no flatten path and will not close, reduce or
offset anything, including the approved AAPL holding.

## 7b. Unexpected fill: recovery procedure

If the smoke test fills (partly or fully), nothing is retried, offset or flattened. The order
is identified by its client key and by the journal record that created it.

```sh
./build/ibkr/paper_recover --account DU******** \
  --instruments instruments/aapl.inst.csv,instruments/mcl-2027-02.inst.csv \
  --journal results/paper-smoke/run-<ts>.journal --port 4002
```

It reports, read-only: every journaled order and its terminal state, realised P&L, the
managed / external / broker quantity per contract with mismatches flagged, working orders at
the broker, exposure from the broker's net quantity at the best available mark (naming the
source, and saying when a position has no usable price), and a numbered action plan. It exits
non-zero when anything is unresolved and never writes to the journal it reads.

Closing a position is a separate, explicitly authorized run - a limit order through
`paper_smoke --side sell`, never a market order:

```sh
./build/ibkr/paper_smoke --instruments <catalogue> --symbol <SYM> --side sell \
  --quantity <qty> --limit-price <tick-aligned> --execute --enable-orders yes \
  --confirm-account DU******** --journal <NEW journal>
```

An uncertain outcome (no acknowledgement, an unconfirmed cancel, a lost connection) writes an
`.alert` file beside the journal and prints a prominent banner; the journal stays the evidence
and the session halts rather than looking healthy.

## 8. Kill switch

`engine.kill("reason")` journals `exec_kill` and blocks every new submission; replay
restores it after a restart. An optional kill file (`kill_file` constructor argument) makes
it operable without code: if the file exists at startup, the engine is halted. The smoke
driver does not read a kill file — it is a short, watched run.
