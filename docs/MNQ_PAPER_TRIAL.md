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
