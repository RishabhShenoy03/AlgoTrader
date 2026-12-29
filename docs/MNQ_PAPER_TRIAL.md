# MNQ paper-trading trial: audit, pipeline and proposed first trial

Status: **disarmed**. Nothing in this work places, modifies or cancels an order; the tool has no
broker attached, the config authorises nothing, and every numeric limit is unset on purpose.

## 1. What already existed

| Area | Where | Notes |
| --- | --- | --- |
| Signal and knowability | `Shadow.hpp` (`replay_session`, `deadline_view`), `Arms.hpp` (`plan`) | Delayed-feed receipts, one trade per session, frozen parameters |
| Contract and roll | `contract.json`, `scripts/mnq_shadow_roll.py` | Two-complete-session rule, effective at a session open; `next` now MNQ-2027-06 |
| Market data | `scripts/mnq_shadow_collect.py`, `ibkr-history` | 1-minute delayed historical bars, first-seen receipt times |
| Broker interface | `Broker.hpp`, `IbkrBroker.*` | `managedAccounts` verification, DU-only config, snapshot/exec/order mapping |
| Order lifecycle | `Execution.hpp/.cpp` | Journaled client keys, quarantine, reconcile, kill/resume, daily realised loss |
| Paper preview | `tools/paper_smoke.cpp` | Preview by default; requires explicit arming and a DU allowlist |
| Reconciliation | `ExecutionEngine::reconcile` | Adopts open orders, books executions, fails closed on unexplained positions |

## 2. What was missing, and what was added

`include/PaperTrial.hpp`, `tools/paper_trial.cpp`, `tests/paper_trial_tests.cpp`,
`configs/mnq-paper-trial.conf`.

* **Signal → decision time.** `signal_from_received` only sees bars whose `observed_utc` is at or
  before the decision instant; `decision_utc` is the receipt of the trigger bar, never its market
  label.
* **Intent and idempotency.** `client_key = mnq:<arm>:<session>:<side>` — one order per arm and
  session, ever. Repeats, restarts and duplicate broker events map onto the same key.
* **Risk gates** layered on `ExecutionEngine`: disarmed by default, DU account in the allowlist,
  `managedAccounts` verified, all limits configured (zero means *not authorised*), kill switch,
  trading window, quote freshness, notional and position limits.
* **Dry run** writes an audit record and returns the exact `ExecCheck` an armed submission would
  use — from a broker object (`NoBroker`) whose `submit()` throws.
* **Kill switch**: presence of the file blocks new submissions. It does not cancel or flatten
  anything; that remains an operator decision.
* **Audit**: JSON lines with event, UTC, masked account, arm, session, client key, side, quantity,
  decision time, price, price source, price timestamp, verdict and reason.

## 3. Isolation

| Client | Purpose | Id |
| --- | --- | --- |
| shadow collector (active) | MNQ-2027-03 bar collection | 91 |
| shadow collector (next) | MNQ-2027-06 volume | 92 |
| paper trial (future, armed) | reserved | 97 |
| ad-hoc read-only probes | contract lookup, quotes, status | 93–96, 98 |

The new tool opens no session at all. A future armed process must use 97 and nothing else; 91 and
92 belong to the running shadow and must never be reused.

## 4. Shadow state at the time of writing

Session 2026-12-28 in progress (opened 2026-12-27T23:00Z, closes 2026-12-28T22:00Z): MNQ-2027-03
only, contiguous 1-minute bars, polls rc=0. Ten earlier sessions 1380/1380 (2026-12-24 1155/1155),
one contract each, one ledger row each, balances reconciling to the cent. Dec 15 remains flagged
`mixed_session`, `reconstructed_single_contract` (March-contract retrospective; execution unknown).

**Timing discrepancy.** An earlier report said "the 10:09Z bar arrived at 10:10:12Z". It did not:
10:10:12Z was the receipt of the **09:59Z** bar. The 10:09Z bar was received at **10:19:52Z**
(`observed_lag_s` 652). Across the March feed: min 652 s, median 793 s, p95 ~10.9 h for gaps
repaired by backfill, none under 300 s. The feed is delayed historical data (~10–13 minutes), and
"10–15 minutes" described the same phenomenon with a wider bound.

## 5. Paper account and market data (read-only checks)

* Gateway port 4002, account `DU*****02`: cash ~1.00M USD, **positions 0, open orders 0**.
* `managedAccounts` verification is implemented in `IbkrBroker` and required by the arm gate.
* Contract: MNQ-2027-03 con_id 840227399 (active); MNQ-2027-06 con_id 866514785 (next, looked up
  2026-12-28). Both pull 1-minute history.
* Quotes: `--market-data-type 3` (delayed) returns bid/ask/last (e.g. 28003.2 / 28004.0). Live
  (type 1) previously returned error 354 (not subscribed): **no live market-data subscription**.
  A delayed feed is sufficient to *consider* a trial only with an explicit staleness cutoff and
  the understanding that paper fills are IBKR's simulation, not evidence of real fills.

## 6. Proposed first paper trial (not started)

* Arm: **ORB only** (breakout of the 08:30–09:30 CT range, 2R target, 50 pt stop, flatten 15:09
  CT). The controller is the baseline to beat; Monday-long trades too rarely (13 in 69 sessions)
  and combined inherits ORB's fragility without adding sample. Sample is 69 sessions: treat any
  result as provisional.
* Contract: MNQ-2027-03 until the predeclared roll; quantity 1; market on entry and exit.
* Entry at the first delayed bar that confirms the breakout; exit at stop/target or the flatten
  deadline.
* Quotes are delayed: risk sizing uses the delayed mark with an explicit stale cutoff; the paper
  fill is IBKR's simulation and must be recorded separately from both backtest and shadow numbers.
* Failure handling: late signal → no order; missing/stale quote → no order; disconnect → the
  engine quarantines and refuses to resubmit; rejected stop/exit → manual review (the kill switch
  stops new entries, positions are not auto-flattened by this tool).
* Preflight and monitoring: `--check`, reconciliation of positions/open orders, daily realised
  P&L vs budget, one ledger row per signal, audit JSONL reviewed daily.
* Evidence before arming (proposed, not proof of edge): ≥20 forward shadow sessions with complete
  data, zero unexplained gaps, delayed-feed decision times audited, a clean dry-run week, and
  explicit operator sign-off on the limits and the delayed-data caveat.

## 7. What would need approval

1. The numeric limits (quantity, max position, max notional, daily loss, stale cutoff) in
   `configs/mnq-paper-trial.conf`.
2. The account allowlist (supplied locally, not committed).
3. Whether a delayed-data quote may price a paper order, and the staleness cutoff that makes that
   acceptable.
4. A separate, explicit "arm" instruction for the first order — the code defaults to disarmed and
   the tool cannot submit at all.

## 8. Market data: what the paper account can see

* `--market-data-type 1` returns **IBKR error 354**, "Data entitlement missing ... Delayed market
  data is available". `--market-data-type 3` returns bid/ask/last with `marketDataType` = 3.
* IBKR's API reports the effective type per request through the `marketDataType` callback; the
  adapter records it and marks delayed tick types (66/67/68) as type 3, frozen as 4. A quote is
  never assumed live because it was requested as live.
* Official IBKR pricing (portal.interactivebrokers.com/en/pricing/market-data-pricing.php, read
  2026-12-28): CME Real-Time **L1 USD 1.55/month** for non-professional (Pro: N/A), fee waived in
  months with ≥ USD 20 commissions; CME Real-Time (L1+L2) USD 145; CME L2 USD 12.10. US Securities
  Snapshot and Futures Value Bundle **USD 10/month** includes *snapshot* top-of-book for CBOT,
  CME, COMEX, NYMEX, waived with ≥ USD 30 commissions. US Futures Value Bundle PLUS USD 5 (needs
  the USD 10 bundle, adds depth). US futures data requires US Futures Trading Permissions, and a
  minimum equity of USD 500 to hold subscriptions. CME delayed data is 10 minutes.
* A paper account has no subscriptions of its own. IBKR's FAQ: it can share the live user's
  subscriptions — Client Portal → Settings → Account Settings → Paper Trading Account → "Share
  real-time market data with your paper trading account", but this needs a **live, funded
  account** with the subscription, takes up to 24 working hours, and the live and paper sessions
  must be on the same device to both receive live data at once.
* The 28003.2 / 28004.0 sample was **formatting**: the tool printed with default six significant
  digits, so 28003.25 displayed as 28003.2. With `setprecision(10)` the same feed returns
  27966/27966.5, 27968.5/27969.25, 27973.5/27974 — all quarter-point multiples.

## 9. Infrastructure: real code vs tested-only

Real, already wired: `IbkrBroker` (connect, managedAccounts verification, snapshot, order status,
executions, commissions, submit/cancel) — exercised read-only by `paper_smoke`; `ExecutionEngine`
(installs its own broker callbacks in `open()`, journals, reconciles, quarantines, kill switch,
position and P&L book); `EventJournal`.

New and only exercised against a fake broker: `PaperTrader` (gates, dry run, audit), the
`signal_from_received` bridge, and the MNQ order construction.

Still to build before a paper order: a runner that owns the loop (ticker mapping, snapshot →
reconcile → gate, quote polling); exits (stop, target, flatten at 15:09 CT, cancel at close) —
`ExecutionEngine` has no bracket/OCO or flatten logic; handling of partial fills on exits;
periodic reconciliation while a position is open; a resolve path for quarantined orders; and an
explicit arming routine that records the operator's approval.

Daily loss: `ExecLimits::max_daily_realized_loss` counted **realised P&L only**, so a position
that was down but open did not count; and the gate blocked every order, including one that would
have closed the position. Both fixed: `include_unrealized_in_daily_loss` adds the open position at
the order's mark, and a reducing order (opposite side, no larger than the position) is never
blocked by the loss gate.

## 10. Revised trial design: receipt-time, not level-at-breakout

The retrospective result assumes an entry at the breakout level, but the signal is derived from
bars delivered ~11 minutes late. A market order at that moment is a different bet: it fills
wherever the market is, not at the level. Two separable tests:

1. **Receipt-time paper trial (needs a live quote).** When the delayed bar arrives and confirms
   the breakout, read the live quote at that instant and either take it with a limit at
   ask + k ticks or skip. This measures the gap between the level and the price actually
   available. It needs real-time data (CME Real-Time L1, or the shared live subscription).
2. **Delayed-data trial (possible today).** Entry only by limit at the level (or level + a small
   cap), with a timeout and cancel; no market orders. A fill then means the market came back to
   the level, which is a different population of trades from the backtest, and the difference is
   the measurement.

In both, exits should be placed as resting stop/target brackets at entry so they do not depend on
a delayed feed, with the flatten done by a timed market-on-close-style exit.

## 11. Runner (receipt-time v1, disarmed)

`include/PaperRunner.hpp` implements the frozen rules in `docs/MNQ_RECEIPT_TIME_V1.md`: entry by
limit at the live touch when the signal is received (skipped without a live quote, a fresh quote,
a sane spread, or if the level has moved more than the cap), stop/target exits on live quotes,
a timed flatten at the deadline, one exit at a time, exits sized from the position and never
larger, and a halt plus kill switch on any position it cannot verify or any fill larger than its
order. `ExecutionEngine` now lets reducing orders through a halt and past the entry-level price
freshness rule, because a halt must not trap a position; overfills are still refused and halt the
engine. Tests: `paper_runner_tests` (fake broker, 59 checks).

Not implemented: a resting broker-side stop (OrderType has no stop), the live quote polling loop
in a process, and arming.


## 12. v2 runner: broker-held stop, overfills booked, wiring

- `OrderType::Stop` with `stop_price`, journalled (backward-compatible field), sent to IBKR as
  `STP` with `auxPrice`. The sample-size journal records `reduce_only`, so a reduce-only order
  filling with no position or reversing one is flagged.
- The runner places a resting broker stop (tag `exit-stop`), cancels it before a target or the
  flatten and waits for it to be terminal; `CancelPending` counts as working, so nothing is
  placed on top of an order the broker may still hold. Unprotected windows are listed in the
  header of `include/PaperRunner.hpp` and in `docs/MNQ_PAPER_RISK.md`.
- `ExecutionEngine` books every broker-reported execution in full. An overfill or a reversing
  reduce-only fill sets `reconciliation_required`; `reconcile()` no longer clears that; only
  `acknowledge_reconciliation()` + `resume()` does. `resume()` refuses while the flag is set.
- `tools/mnq_runner.cpp` (built with the IBKR preset) is the read-only wiring tick: it connects
  read-only, lets the engine replay and reconcile the journal against one snapshot (positions
  and open orders adopted), recovers the runner's position and stop, and prints the state. No
  submit/cancel path exists in it; the adapter refuses submission read-only.
- Entry window is exchange time (America/Chicago) with the US DST rule; `utc_from_ct()` is used
  for the close (16:00 CT) and the flatten (15:09 CT). Tests cover both offsets.


## 13. OCA pair mode and baseline wiring

- `RunnerRules::oca_pair` (default off) rests stop and target together in one OCA group
  (adapter sends ocaGroup/ocaType 1); partial fills are replaced, a rejected stop halts, a
  disconnect leaves both orders at the broker, a flatten cancels both first. Fake-broker tests:
  8 new cases (141 runner checks total). docs/MNQ_PROTECTION_ANALYSIS.md has the verified IBKR
  behaviour vs the assumptions and the remaining unprotected intervals.
- mnq_runner --baseline loads an operator-approved baseline only; an unapproved proposal is
  refused with a message. The proposed AAPL baseline and its verification are in
  docs/MNQ_AAPL_BASELINE.md.
- Fixed a latent bug in the runner: order() returned a pointer into a temporary optional from
  ExecutionEngine::find(), so the object it pointed at was already gone (diagnosed while adding
  the OCA path; it had made the target branch read garbage). It now returns the optional by value.


## 14. Reconnect recovery vs the daily Gateway restart

At 15:45Z (23:45 Asia/Singapore) the Gateway restarts (IBC AutoRestartTime); the collector
loses one poll and catches up at 15:50Z. `Runner::recover_on_reconnect(snapshot, now,
quote)` is the recovery entry point: fresh complete snapshot, engine reconcile (executions,
positions, open orders), order-detail and protective-stop checks, then resume; anything it
cannot establish leaves the runner halted with the kill file written (alert) and sticky. No
order is resent or replaced because its status is uncertain. Details and the fake-broker test
list: docs/MNQ_PROTECTION_ANALYSIS.md "Safe recovery across the scheduled Gateway restart".

The daily watchdog (~/.hermes/scripts/mnq_shadow_watchdog.py, Hermes cron daily 23:25Z) is a
silent no-agent check: for every scheduled session whose close+75 min has passed it requires
all four arms' outcomes, exact bar count against the schedule's expected count (early closes
carry 1,155), normal finalize_reason, and a valid ledger/balance; holidays are absent from the
schedule and produce no alarm; a missing session alarms for every arm. Exceptions return 2 with
a logged WATCHDOG FAILED line so cron raises an error alert; clean days are only logged in
~/.hermes/logs/mnq-shadow-watchdog.log. A stopped cron runner cannot self-report.


## 15. Recovery guards and Dec 29 timing note

Recovery cannot submit/modify/cancel in a disarmed or read-only session; a missing stop is
reported as unprotected instead of sent. Full remaining stop coverage, contract/side/price/OCA
and operator-halt/kill-switch rules: docs/MNQ_PROTECTION_ANALYSIS.md "Recovery guards". The
journal persists `oca_group` so OCA details survive a restart.

Timing note: the 2026-12-29 progress report was taken at 15:34Z (latest poll 15:30Z, 980 bars per
feed). Its mention of a "15:45Z failed poll" referred to the recurring daily Gateway restart
already observed on Dec 28 and earlier, not to Dec 29 (whose 15:45Z poll had not run yet). Dec 29's
own 15:45Z polls failed as expected and its 15:50Z polls caught up; no manual pulls were used.
