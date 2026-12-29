# Forward shadow test — December 11, delayed and observation-only

The service collects **delayed historical bars** and records what the four frozen arms would have
signalled using only bars that had actually been received. It cannot price an execution and does
not pretend to: every fill shown is the backtest's assumption, labelled. **No orders, no
subscription change, no purchase, no GC sampler change.**

Research start: **session 2026-12-11** (opens 2026-12-10 23:00Z). Nothing before it is part of the
test.

## 0. Why this is observation-only rather than a full shadow

`--market-data-type 1` returns `IBKR error 354: not subscribed`, and every bar arrives about ten
minutes after its interval closes. There is therefore **no independently timestamped price** at the
moment a decision must be made. The test can answer *when did the feed make the signal knowable,
and how far had price moved by then* — it cannot answer *what would a fill have cost*. Anything
that looks like a fill below is the retrospective backtest, clearly marked.

## 1. Three times, never conflated

| Record | Meaning | Source |
| --- | --- | --- |
| `market_ts` | the interval the bar describes, as labelled by the venue | the bar itself |
| `observed_utc` | wall-clock instant this process **first saw** the bar in a completed pull | collector, `time.time()` at pull return |
| `nominal_delay_s` | an assumed feed delay (600 s), stored as its own column | assumption, **never** added to a market time and called a receipt |

`live/observed.csv` keeps the **first** observation of each bar and never rewrites it; a re-pull or
a restart cannot relabel a bar. `live/polls.csv` records every poll: start, end, rc, bars returned,
new bars, newest market time. `observed_lag_s = observed_utc − market_ts` is measured, and includes
both the feed delay and the timer cadence.

Live evidence from the first polls (2026-12-10):

| Poll | Bars | New | Newest market bar | Lag |
| --- | ---: | ---: | --- | ---: |
| 16:24:36→16:24:38Z | 1,035 | 1,035 | 16:14:00Z | 638 s |
| 16:24:38→16:24:40Z | 1,035 | **0** | — | — (dedup) |

## 2. Decisions use only received data

`replay_session()` walks a session in **receipt order**. The 08:30–09:30 CT range is complete only
when its last bar has arrived (not when the clock passes 09:30), and a breakout is detected only on
a bar already delivered. If three bars arrive in one poll, the signal is stamped at that poll, not
at the first bar's label. A missing range bar means the range never completes and no signal forms —
the session is reported as `range bars never all arrived`, with the backtest's own trade listed
alongside as `retrospective_traded: true` so the gap is visible rather than silent.

## 3. The deadline

At 15:09 CT the runner reports the **newest bar actually held**, and its staleness. It never uses a
15:08 or 15:09 bar as if received on time, and never presents that price as executable. Recorded
sessions show a median staleness of **900 s** at the deadline (600 s feed + 300 s cadence), e.g.
2026-10-27: deadline 20:09Z, newest bar held 19:54Z, price 29,811.50 — 15 minutes old.

Early closes move the deadline with the exchange; the calendar carries 2026-12-24 at 12:15 CT
(1,155 bars), and the recorded 2026-11-26 (12:00 CT) and 2026-11-27 (12:15 CT) sessions flatten on
the 17:59Z and 18:14Z bars, not on 21:09Z.

## 4. Three separate outputs

Per traded session, `outcome.json` contains:

- `retrospective` — entry level, exit, net: **what the backtest would have assumed**. Reference
  only, explicitly "not a fill".
- `prospective` — trigger bar, `signal_knowable_utc`, `price_then`, and the difference from the
  level as **signed** (`signed_diff_points`, positive = adverse for that side) plus absolute.
- `execution` — `"unknown"`, with the reason. No price, no fill, no net.

`signals.csv` writes both rows (retrospective and prospective) side by side, `execution.csv` records
the unknown status, and `marks.csv` carries the retrospective equity used for drawdown.

The dry run shows why the sign matters — roughly half of the prospective differences are
*favourable*:

| Arm | Signals | Adverse (median) | Favourable (median) |
| --- | ---: | --- | --- |
| ORB | 17 | 11 (+16.25 pts) | 6 (−5.62 pts) |
| Combined | 18 | 12 (+16.00) | 6 (−11.12) |
| Control | 31 | 16 (+19.62) | 15 (−25.50) |

## 5. What each session persists

`<out>/<arm>/sessions/<trade_date>/`: `signals.csv` (retrospective + prospective rows),
`orders.csv` (reference order, "not sent"), `execution.csv` (status unknown), `marks.csv`
(retrospective equity), `bars_meta.csv` (market time, observed time, staleness, contract, source)
and `outcome.json` (the three blocks above plus bar counts and missing minutes). `ledger.csv` and
`state.json` sit beside `sessions/`. Every record carries `hypothetical: true`; the account figures
carry `accounting: retrospective_only`.

`bars_meta.csv` is gitignored (it dwarfs everything else and every run regenerates it); a sample is
kept at `dryrun/sample-bars_meta-2026-10-27.csv`.

## 6. Tests

`tests/shadow_tests.cpp` — **30 checks**, all passing:

- receipt gating: a bar not yet received is excluded; staleness is measured from the bar's label
- signal waits for its own bar; the range is ready only when its last bar lands
- a slower delivery moves the signal by exactly the difference
- a missing range bar blocks the signal and records why
- missing minutes are listed exactly
- poll cadence: bars delivered in one poll stamp the signal at that poll
- the deadline uses only received data; no receipt means no price
- signed difference by direction, including that the absolute difference is direction-blind
- a contract roll travels with the observation and keeps the receipt time

Integration checks on the recorded series with a synthetic 300 s cadence (labelled
`synthetic_cadence_model`, never mixed with live rows):

| Check | Result |
| --- | --- |
| Duplicate prevention | re-run with the same as-of: `processed=0 already=18` |
| Restart | 9-then-8 sessions across two invocations == 17 in one pass; ledger and signals identical |
| Missing bars | 5 range bars dropped → session skipped, `bars_missing: 5`, `retrospective_net: 761.26` recorded |
| Forced close | 360/360 deadline blocks populated; median staleness 900 s |
| Contract roll | unit-tested; the live seam is decided by `contract.json` and written to `roll.csv` |

**Reconciliation**: the retrospective path reproduces `prop_arms` to the cent — Monday 49,986.56,
ORB 53,011.92 (pass 2026-11-19 21:09Z), combined 53,430.68 (pass 2026-11-20 21:09Z), control
50,430.56. This shows the two agree *where they intentionally share assumptions*; it is **not**
independent validation of any fill, because the same `plan()` and `Simulator` code produced both.

## 7. Service

Installed as user units and **started** on 2026-12-10; first tick is the next 5-minute boundary,
first *collecting* tick at 22:55Z (5 minutes before the 2026-12-11 session opens at 23:00Z).

```
~/.config/systemd/user/mnq-shadow.service   Type=oneshot, runs scripts/run_mnq_shadow.sh
~/.config/systemd/user/mnq-shadow.timer     OnCalendar=*:0/5, Persistent=true
```

`run_mnq_shadow.sh` exits immediately outside a session window (open −5 min to close +40 min), so a
5-minute timer costs nothing overnight; inside the window it collects one poll, then refreshes the
four arms. Output paths:

| Path | Contents |
| --- | --- |
| `research/mnq-shadow-20261210/live/observed.csv` | every bar with its **first** observation time |
| `research/mnq-shadow-20261210/live/polls.csv` | one row per poll, with rc and new-bar count |
| `research/mnq-shadow-20261210/live/{collect,analysis}.log` | service logs |
| `research/mnq-shadow-20261210/run/<arm>/` | per-session signals, execution status, outcomes, ledger, state |
| `research/mnq-shadow-20261210/contract.json` | active and next contract, roll rule |
| `configs/prop-topstep-50k.conf` | frozen rules (`6656c15d…adcb`) |

Stop:

```sh
systemctl --user stop mnq-shadow.timer mnq-shadow.service
systemctl --user disable mnq-shadow.timer
```

Nothing in this path can submit an order: `ibkr-history` requests historical bars, and `prop_shadow`
reads CSV and writes files.

## 8. What this test cannot answer

- **Fill prices, slippage, or realised P&L.** Without a live, timestamped price, execution stays
  `unknown`; the account figures are the backtest's assumption replayed forward, not trades.
- **Whether the rule survives its own delay as an executable strategy.** It measures the distance
  between the assumed level and the price known at decision time — 17–20 points median adverse on
  roughly two thirds of signals, favourable on the rest — and leaves the interpretation open.
- Anything about funded payouts: activation, funded rules and payout caps are not modelled.
- One path per arm is not a probability, and this is one contract in one month.
- The roll's volume comparison uses delayed bars; a late roll would price expiry-week liquidity.

## 9. Repair of 2026-12-27: finalization and the roll

Two defects in the December run, both fixed here; strategy rules, costs, the read-only posture
and the 5-minute collection schedule are unchanged.

**What was wrong**

1. *Early finalization.* A session was finalized at `close + one bar`, so it was written at
   ~22:05Z with the last five minutes still in flight (feed delay ~10 min). Every session was
   recorded `1375/1380` (2026-12-24: `1150/1155`) and could never be corrected, because a
   finalized session was replayed rather than revisited.
2. *Mid-session roll.* The roll check counted any session row, including one fifteen minutes
   old. It fired at 2026-12-14T23:15:14Z on five bars of 2026-12-15 and switched the contract
   inside that session, leaving 5 bars of MNQ-2026-12 followed by 1,375 of MNQ-2027-03.

**What changed**

- `shadow::finalize_decision` — a session is final only when the calendar's expected bar count
  has arrived (`bars_expected` from the schedule, so an early close expects 1,155). After a
  grace period (default 60 minutes, `--grace-minutes`) an incomplete session is finalized *as
  incomplete* and says so.
- Repair path — a session recorded incomplete whose bars have since arrived is rewritten once,
  stamped `repaired_utc`, and its ledger row is replaced in place. The ledger is rebuilt from one
  row per session, so a repair cannot produce a duplicate.
- Contract selection — a session's bars are grouped by contract. The session's own feed decides
  it when one contract holds every expected bar; an auxiliary feed is used only to complete a
  session the primary feed cannot. Two complete contracts on one session is ambiguous and is
  excluded rather than guessed. `mixed_session` now means the session's own feed carried more
  than one contract.
- `scripts/mnq_shadow_roll.py` — volumes come only from sessions where BOTH contracts have their
  full expected bar count; a decision is recorded as `pending_roll` with
  `effective_open_utc` (the next session open) and applied only at that instant, before the
  tick's collection. `roll.csv` now carries `effective_open_utc`, `applied_utc` and a note; the
  historical row is preserved with the note that it was applied mid-session before the fix.

**Preservation.** Everything before the repair is in `archive/pre-repair-20261227/` — the four
run directories, `observed.csv`, `observed-next.csv`, `polls.csv`, the logs, `roll.csv`,
`contract.json` and `SHA256SUMS`. The repaired records carry `"repaired_utc"` and
`"original_data_complete": false`.

**2026-12-15.** The main feed holds 5 bars of MNQ-2026-12 (23:00–23:04Z) and 1,375 of
MNQ-2027-03; the next-contract feed holds the 5 missing MNQ-2027-03 bars for the same minutes,
observed at 23:15:14Z. Union = 1,380 MNQ-2027-03 bars, none missing, so the session is
reconstructed as a single contract and flagged `mixed_session: true`,
`reconstructed_single_contract: true`. No bar was invented and every original arrival time is
kept.

**Effect on the records.** Bars 1375 → 1380 (2026-12-24: 1150 → 1155) on all ten sessions,
`data_complete` false → true, contract recorded on each. Trades and nets are unchanged except
**2026-12-24**, the early close, where the five missing bars contained the flatten bar
(18:14Z): ORB and combined −312.74 → **−270.74** (+42.00). Every other row is identical, and
the ledger now reconciles with the running balance to the cent.

**Tests.** `shadow_tests` covers 45 checks, including: a session short of expected bars is not
final; 1,150 of 1,155 is not final for an early close; after the grace period a session is final
and incomplete, and is repaired only once its bars arrive; a complete record is never rewritten;
a roll decided 15 minutes into a session takes effect at the next session open and never at the
decision instant. Integration: a re-run of the repair reports `processed=0 already=10`, the
ledger holds ten rows for ten sessions, and a synthetic two-session fixture rolls pending at
23:00Z and applies only once that open has passed.

### 9b. Follow-up, same day: exact grid and the analysis window

**Completeness was a row count.** `tidy()` collapses duplicate minutes, so a session with one
gap plus one duplicate — or one gap plus one off-grid bar — had the right count and was called
complete. `shadow::covered_bars` now walks the calendar grid `open + k*interval` for
`k < (close-open)/interval` and counts how many of those exact timestamps are present, once.
A duplicate minute counts once; a bar that is not on the grid is recorded as `bars_off_grid`
and never stands in for a missing minute; a bar at `close` belongs to the next session. The
same function decides `data_complete`, the `bars_received` figure, and which contract covers a
session. Verified over the ten stored sessions: 1,380/1,380 (2026-12-24 1,155/1,155), zero
missing, zero duplicates, zero off-grid.

**Nothing ran after close+40, so the grace period could not expire.** The tick window ended at
`close + 40 min` while the grace deadline was `close + 60 min`: a session short of bars at
close+40 was never finalized as incomplete, and a later poll could not reach the repair. The
runner now has two windows — `collect` open−5 → close+40 (unchanged, still the only polling)
and `analysis` close+40 → close+grace+15, which runs no polling but does run the roll check and
the analysis. A session still short at the grace deadline is finalized as INCOMPLETE with
`"skip": "bars missing after the grace period; excluded until repaired"`, keeps its
`bars_received`/`bars_missing` (e.g. 1,150/1,155, 5 missing), stays out of performance, and is
rewritten with `repaired_utc` and `original_data_complete: false` when a later poll delivers
the bars. Demonstrated end to end on 2026-12-24: a tick at close+65 min recorded 1,150/1,155
incomplete; the same session with the last five minutes present was repaired, ledger still one
row, net −270.74.

`--grace-minutes` is now passed explicitly by the runner from the same `GRACE_MIN` the window
uses, so the two cannot drift.

### 9c. 2026-12-28: next contract resolved, repair path, Dec 15 framing

**Roll monitoring was blind from 2026-12-15 to 2026-12-28.** `next` went null when the December
roll applied, so each tick logged "no next contract configured; nothing to decide" and no roll
could be pending or decided. Resolved with a read-only lookup,
`algotrader ibkr-contract --symbol MNQ --sec-type FUT --exchange CME --expiry 202706`:

    con_id 866514785  MNQ FUT CME USD  expiry 20270617  multiplier 2  minTick 0.25
    class MNQ  tz US/Central  Micro E-Mini Nasdaq-100 Index

Confirmed by a 1-day history pull against 866514785 (669 bars, 2026-12-27T23:00Z..10:08Z). It is
now `next`, with `contracts/mnq-2027-06.inst.csv` and a per-roll `fallback_trade_date`
(2027-06-14) — the old fixed 2026-12-15 fallback would otherwise have fired a roll at the next
open the moment `next` was set. The next-contract feed wrote 669 bars, volume 887 against
MNQ-2027-03's 679,332, so no roll is due.

**How missing bars are actually obtained.** Polling stops at close+40 by design. The next tick
opens at 22:55Z, 55 minutes after the close, and its `1 D` pull returns the last *completed*
trading session rather than the last 24 hours — verified with
`ibkr-history --duration "1 D" --end-time 20261227-22:50`, which returned 2026-12-24's 1,155
bars 2.5 days after that session closed. So a bar missing at close+40 is fetched at 22:55Z and
repaired by the analysis in that same tick. If that tick is lost, a `1 D` pull during the next
open session returns the *current* session, not the previous one, and the gap has to be asked
for explicitly: `mnq_shadow_collect.py --duration "1 D" --end-time <YYYYMMDD-HH:MM:SS>`, which
records the true arrival time (`observed_utc` = the backfill instant, e.g. 2026-12-28T10:19:48Z,
lag 386,388 s) and is repaired on the next analysis pass. Neither path invents a receipt.

**Collector keying.** `observed.csv` was keyed by `market_ts` alone; once a roll happens the same
minute exists for the old and the new contract, so the new contract's bar would have been
dropped as "already seen". Now keyed by `(contract, market_ts)`.

**Dec 15 is a March-contract retrospective.** The record is an MNQ-2027-03 reconstruction
(`mixed_session: true`, `reconstructed_single_contract: true`), valid as a retrospective and as
a decision-time audit: its prospective times are 18:55:12Z, after the five substituted bars
(observed 2026-12-14T23:15:12Z) had been held for ~19.6 h, and no bar arriving later than the
decision is used. It is not a fill: execution stays `unknown`, and the +231.26 per arm is the
backtest's level assumption, not something the shadow could have executed.

### 9d. 2026-12-29: ledger schema fixed and legacy no-trade rows migrated

`ledger.csv` has one header and one row per session, **eight columns**:

    session,arm,side,retro_entry_utc,retro_exit_utc,retro_net,execution,reason

A trade row carries `long|short`, both UTC instants and a numeric `retro_net`. A `no_trade` row
carries the same eight fields with the entry/exit/net fields **empty** (empty means "not
applicable", never zero), `execution` = `unknown` and a reason. Sessions are unique and increasing.

The writer emitted `no_trade` rows with one comma too few (`...,no_trade,,,unknown,...`, 7 fields),
which shifted every column a CSV reader reads by name. Nine rows were affected: orb 2026-12-21
(1 row) and monday 8 non-Monday rows. Fixes:

- `shadow::no_trade_ledger_row()` in `include/Shadow.hpp` is now the only writer of a no-trade
  row; `prop_shadow` calls it. `shadow_tests` checks the eight columns (54 checks).
- The nine rows were migrated in place by inserting the missing empty `retro_net` field; no other
  byte changed, no row was added or removed, outcomes are untouched. Originals are preserved in
  `archive/ledger-schema-fix-20261229/` with `manifest.json` (sha256, line counts, bad line numbers).
- `scripts/shadow_ledger.py validate|migrate|selftest` is the schema check (also registered as the
  ctest `shadow_ledger_schema`). `validate` checks header, column count, side/fields, timestamps,
  numeric net, one row per session, and reconciles `50000 + Σ retro_net == state.balance` and row
  count against `sessions_already_done`.
- Verified after a scheduled tick rewrite: all four ledgers valid, balances unchanged
  (orb 51,448.60; combined 50,744.86; monday 49,993.28; control 49,775.36).

### 9e. 2026-12-29: the 15:45Z gateway restart

Every day the Gateway is restarted at **23:45 local (Asia/Singapore, fixed UTC+8) = 15:45Z**:
IBC `AutoRestartTime=23:45` with `~/Jts/jts.ini` `TimeZone=Asia/Singapore` (the host is also
Asia/Singapore, no DST); the settings directory is written at 23:45:01, the new Java process
starts at 23:46:02–04 and authentication finishes by 23:46:09 (`~/Jts/launcher*.log`; every
launcher log since 2026-12-22 begins with `IB GATEWAY RESTART` at 23:46:03). The collector shows
the same signature every weekday: the 15:40 poll succeeds, the 15:45 poll fails with "cannot
connect to paper TWS/Gateway", the 15:50 poll succeeds. Downtime is about one to two minutes;
the 5-minute poll bounds it at ≤ 5 min. No data is lost because the delayed feed lags ~10 min:
the 15:50 poll took 10 new bars (5 + the 5 the failed poll would have taken).

The **UTC time does not shift with DST** because the host clock is UTC+8 year-round and the
restart follows the host clock. Relative to the CME session it does move: 15:45Z is 09:45 CT in
winter (CST) and 10:45 CT in summer (CDT). In the trial's 09:30–15:00 CT entry window that is
15 minutes after the open in winter, 75 minutes after it in summer.

Effect on a paper runner: the TCP connection drops; broker-held stops/OCA legs stay working at
IBKR, but the runner cannot see fills, resize stops, place a target, or flatten while it is down.
`Runner::tick()` treats an unreachable broker as a halt and writes the kill file, so unless the
runner is restarted and recovered (`recover()` adopts the position and resting stop), a position
open across 15:45Z would keep only its broker stop — not its runner-managed target or the 15:09 CT
flatten — until the operator intervenes. A future runner needs either a resumable reconnect path
or a pre-15:45Z guard (e.g. no new entries near the reset plus a recovery task), decided before
arming.


### 9f. 2026-12-29: recovery guards; timing note

Reconnect recovery never submits, modifies or cancels in a disarmed or read-only session: a
missing stop is reported as an unprotected position (halt + alert) rather than sent. A working
stop must cover the full remaining position (quantity - filled == |position|), on the right
contract, side, price and OCA group; mismatches fail recovery. Kill-switch files and operator
`engine().kill()` halts are not cleared by recovery/reconcile (operator resume only). Details:
docs/MNQ_PROTECTION_ANALYSIS.md "Recovery guards (2026-12-29)" and docs/MNQ_PAPER_TRIAL.md §15.

Timing note: the progress report taken at 15:34Z on 2026-12-29 saw 980 bars at the 15:30Z poll;
its 15:45Z failed-poll sentence described the recurring daily Gateway restart seen on Dec 28 and
earlier, not a Dec 29 event (that poll had not run yet). Dec 29's 15:45Z polls failed and its
15:50Z polls caught up to 1,000 bars on both feeds; no manual pulls.
