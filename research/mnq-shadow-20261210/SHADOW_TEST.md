# Forward shadow test — prepared, not started

Read-only preparation for a forward test of the four frozen MNQ arms. **No service is installed
or started, no orders are sent, no data was purchased, the GC sampler is untouched.** Everything
below is either measured from the paper login today or fixed by a hash.

Research start: **session 2026-12-11** (opens 2026-12-10 23:00Z). Nothing before that is part of
the shadow test; the Nov–Dec and Jun–Sep samples stay as research.

## 1. Frozen before the first session

| Element | Value | Hash / evidence |
| --- | --- | --- |
| Strategy rules | unchanged from the audit: cash-open 60-minute ORB (08:30–09:30 CT range, 2R target, opposite edge stop), Monday 09:30 CT long, combined (Monday else ORB), time-matched control | `include/Arms.hpp`, `tools/prop_arms.cpp` |
| Prop rules | Topstep 50K, trailing-EOD MLL, 15:10 CT flatten, 50 micros | `configs/prop-topstep-50k.conf` `6656c15d…adcb` |
| Simulator | `prop::Simulator` + `arms::plan`, unchanged | this directory's commit |
| Costs | base $0.37 + $0.25/side, 1 tick slip; stressed $0.90 + $0.60, 3 ticks | as audited |
| Session calendar | 24 sessions, 2026-12-11 → 2027-01-15, one early close (2026-12-24 12:15 CT) | `schedule/mnq-forward-sessions-20261210.csv` `72264742…4045` |
| Calendar sources | CME contract `tradingHours` (17:00→16:00 CT) for 815824267/840227399; CME holiday page + lpfutures/discounttrading/ninjatrader for the 12:15 CT Christmas Eve close; Dec 31 regular 16:00 CT, Jan 1 closed | see `build_forward_schedule.py` header |
| Data set used for the dry run | Dec-2026 1-minute trades bars, 2026-10-26 → 12-08 | `bars/mnq-2026-12-1min-raw.csv` `f7b9ae85…5c3` |
| Research start | first forward session 2026-12-11; the dry run used recorded bars and is not part of the sample | — |

## 2. Contract and point-in-time roll rule

Current front month, resolved through IBKR on 2026-12-10:

| Contract | con_id | Expiry | Volume 2026-12-09 | 2026-12-10 (partial) |
| --- | --- | --- | ---: | ---: |
| MNQ Dec-2026 | 815824267 | 2026-12-18 | 3,578,150 | 2,630,809 |
| MNQ Mar-2027 | 840227399 | 2027-03-19 | 20,018 | 20,900 |

Mar is 0.6–0.8% of Dec, so there is no roll question yet. Mar trades at a median **+286 points**
to Dec (range 166–335), which is why the seam must be handled as a contract change and never as a
price adjustment.

**Rule, fixed now and applied by a recorded decision:**

1. Each session, take the two contracts' session volume. Roll when the next contract's volume
   exceeds the front's on **two consecutive sessions**; the roll takes effect at the *following*
   session's 17:00 CT open.
2. Fallback if that never fires: roll at the open of trade date **2026-12-15** — three trading
   days before the 2026-12-18 expiry — so no expiry-week session is ever traded on the front
   month.
3. No position crosses the seam: a trade open at a roll is flattened at 15:09 CT as usual, and
   the next session trades the new contract. P&L is in dollars per trade, so the basis does not
   enter the account.
4. The decision (contract ids, both volumes, decision UTC, seam session) is appended to
   `roll.csv` in the run directory at the moment it is made.

This is the same shape as the Sep→Dec roll already audited, so the two are comparable.

## 3. What the feed actually provides

Measured twice today, on the paper login, no subscription change:

| Probe | Result |
| --- | --- |
| `--market-data-type 1` (live) | `IBKR error 354: Requested market data is not subscribed` … `Delayed market data is available.` |
| 1-minute bars, pulled 16:11:52Z | newest bar `16:01:00Z` → **10.9 min behind** |
| 1-minute bars, pulled 16:15:58Z | newest bar `16:05:00Z` → **10.0 min behind** |

So: **no live bars, delayed bars ~10 minutes behind.** The shadow runner therefore treats every
bar as arriving at `bar_end + --lag`, with `--lag 600` measured, not assumed. A signal is only
emitted from a **completed** bar, and it is stamped with `decision_utc = bar_end + lag`, i.e. the
first instant that bar could exist in the process. Nothing is backdated: if a session's data
arrives late, its `decision_slip_points` records how far the price had moved, and a trade whose
level is already through the stop is marked `missed_on_delayed_feed` instead of filled.

Delayed-bar source, per bar: exchange time is the bar's own timestamp, receipt time is stamped by
the collector, and the source is recorded as `delayed_historical`. No bar is ever mixed with a
quote.

## 4. Deadline and forced exits

The arm's own exit is at 15:09 CT, one minute inside the firm's 15:10 flatten. Three different
prices answer three different questions, measured over the 31 recorded sessions:

| Resolution | modelled (bar starting ≤ 15:09) | knowable at | executable (bar ending ≤ 15:09) | delayed feed at 15:09 (600s) |
| --- | --- | --- | --- | --- |
| 1-minute | the 15:09 bar's close | **+60 s (15:10:00)** | 15:08 close: median gap **5.00 pts**, max 45.50 | median **28.00 pts**, max 373.75 |
| 5-minute | the 15:05 bar's close | **+60 s (15:10:00)** | 15:00 close: median gap **23.75 pts**, max 71.00 | median **45.00 pts**, max 365.75 |

Two conclusions, both uncomfortable and both worth stating plainly:

- The frozen model's flatten price **does not exist before the deadline**. It is the last trade
  before 15:10:00, knowable exactly at the firm's cutoff — a zero-second margin. At 5-minute
  resolution that is unavoidable in the data; at 1-minute it means the model assumes the exit
  happens at the deadline instant, not before it.
- With a 10-minute delayed feed, the newest price the process holds at 15:09 is the **15:00**
  bar. A live shadow cannot exit at the modelled price, and the gap is 28 points median (1m) to
  45 (5m), worst case ~374 points on 2026-10-29.

Early closes move the deadline with the exchange, and the check confirms it: 2026-11-26 (12:00 CT
halt) flattens on the 17:59Z bar, 2026-11-27 (12:15 CT) on the 18:14Z bar — not on 21:09Z. The
forward calendar has one early close, 2026-12-24 at 12:15 CT (1,155 bars).

For the shadow test the exit is therefore defined as: **flatten on the newest completed bar at or
before 15:08 CT**, and record the difference from the modelled 15:09 close in
`fills.csv` (`model=delayed_feed` row). That keeps the rule unchanged and measures the cost of
honesty rather than pretending the price existed.

## 5. What each session persists

`<out>/<arm>/sessions/<trade_date>/`:

| File | Contents |
| --- | --- |
| `signals.csv` | signal, side, trigger bar, bar end, `decision_utc`, the price known then, feed lag, why no signal |
| `orders.csv` | hypothetical order: entry level, stop, target, contracts, deadline |
| `fills.csv` | two rows: `level_assumption` (the frozen model) and `delayed_feed` (what the delay allowed), each with gross, slip, fees, net |
| `marks.csv` | per-bar equity through the trade (entry → exit), the source of the drawdown figure |
| `bars_meta.csv` | every bar's market time, the instant its close existed, its receipt time (market + lag) and its source, plus the gap from the previous bar — this is where a missing or late bar shows up |
| `outcome.json` | net, balance, threshold, session low equity, verdict, bars expected/received, `signal_decision_utc`, `decision_slip_points`, `missed_on_delayed_feed` |

The per-bar `bars_meta.csv` files are gitignored (they dwarf everything else and every run
regenerates them); one sample is kept at `dryrun/sample-bars_meta-2026-10-27.csv`.

`ledger.csv` (one row per session, traded or skipped) and `state.json` (as-of, lag, counters,
balance, threshold, verdict) sit beside `sessions/`. **Every record is labelled
`hypothetical: true`. A simulated pass is not a payout** — activation, funded rules and payout
caps are not modelled anywhere in this repository.

## 6. Dry run on recorded data

Run against the Dec-2026 1-minute series (31 sessions) with the measured 600-second lag, stepping
the as-of time the way a service would:

```
prop_shadow --config configs/prop-topstep-50k.conf \
  --schedule research/mnq-prop-20261209/schedule/cme-equity-index-sessions.csv \
  --bars research/mnq-prop-20261209/bars/mnq-2026-12-1min-raw.csv \
  --arm orb --lag 600 --as-of 2026-11-18T00:00:00Z --out dryrun/resume     # 15 sessions
  ... same as-of again                                                     # 0 processed, 16 already done
  ... --as-of 2026-12-09T00:00:00Z                                         # 2 more, pass reached
  ... fresh directory, one pass to 2026-12-09T00:00:00Z                    # identical ledger
```

| Arm | Shadow final balance | `prop_arms` on the same bars | Trades (shadow/arms) | Skips | resume == single pass |
| --- | ---: | ---: | --- | ---: | --- |
| Monday long | 49,986.56 | 49,986.56 | 6 / 6 | 25 (not a Monday) | **yes** |
| Cash-open ORB | **53,011.92, pass 2026-11-19 21:09Z** | 55,107.78 (research continues past the pass) | 17 / 28 | 1 | **yes** |
| Combined | **53,430.68, pass 2026-11-20 21:09Z** | 54,317.54 | 18 / 29 | 1 | **yes** |
| Control | 50,430.56 | 50,430.56 | 31 / 31 | 0 | **yes** |

- **Trade-level agreement**: every paired trade matches `prop_arms` field for field — session,
  entry instant, exit instant, net to the cent: **0 diffs in all 72 paired trades** (6 Monday +
  17 ORB + 18 combined + 31 control). On ORB and combined the shadow stops at the verdict, so only
  the trades up to it are paired; `prop_arms` continues to 28 and 29 trades because research mode
  records the verdict without acting on it.
The dry run starts four sessions earlier than the audited Nov–Dec sample (2026-10-27 vs 11-02),
which is why its pass balance is 53,011.92 rather than the audit's 53,043.88 — same verdict date,
different starting point, and the 17 differing-prefix trades reconcile against `prop_arms` to the
cent.

- **Duplicate prevention**: re-running the same as-of processes 0 sessions and reports
  `already=16`. Nothing is appended twice.
- **Restart**: three separate invocations produced a ledger **byte-identical** to one clean pass,
  and the same final balance. A restart replays finished sessions through the rules layer instead
  of skipping them, which is what keeps the account state correct.

Three defects the dry run caught, all fixed before this document:

1. `prop_arms` read bars positionally, so a raw 7-column export (`date,ticker,open,…`) put `1` in
   open and booked a **−$59,238** stop on 2026-10-29. Both tools now read columns by header name.
   The frozen Nov–Dec numbers are unaffected: they were produced from the 4-column prepared file.
2. The first shadow build skipped finished sessions on restart, which would have silently reset
   the rules layer to its starting balance. Finished sessions are replayed, not skipped.
3. The Monday arm traded every session because the weekday gate was missing — a different
   strategy, and it showed up as +$444 against the frozen run.

## 7. Service configuration (not installed)

No unit is installed and nothing is enabled. If it is approved, the unit would be:

```ini
# ~/.config/systemd/user/mnq-shadow.service   (NOT INSTALLED)
[Unit]
Description=MNQ shadow test (hypothetical, read-only)
After=network-online.target

[Service]
Type=oneshot
WorkingDirectory=%h/Desktop/projects/AlgoTrader
Environment=LD_LIBRARY_PATH=%h/.local/share/algotrader/build-deps/usr/lib/aarch64-linux-gnu
ExecStart=%h/Desktop/projects/AlgoTrader/build/ibkr/algotrader-shadow \
  --config configs/prop-topstep-50k.conf \
  --schedule research/mnq-shadow-20261210/schedule/mnq-forward-sessions-20261210.csv \
  --bars %h/Desktop/projects/AlgoTrader/research/mnq-shadow-20261210/live/mnq-<contract>-1min.csv \
  --arm orb --lag 600 --as-of now \
  --out %h/Desktop/projects/AlgoTrader/research/mnq-shadow-20261210/run
```

driven by a user timer (e.g. every 15 minutes), with the bar file refreshed by an
`ibkr-history` pull one minute ahead of each tick. Stopping:

```sh
systemctl --user stop mnq-shadow.timer mnq-shadow.service   # if installed
systemctl --user disable mnq-shadow.timer
```

Nothing in this configuration can submit an order: `prop_shadow` has no broker code, only a CSV
reader, and the pull it depends on is `ibkr-history --output`, which is read-only.

## 8. Limitations to review before starting

- **Ten-minute delayed data is the binding constraint.** Every signal is stamped with the instant
  it could be known, which is ~10 minutes after the bar closed, and the flatten price the model
  uses does not exist until the deadline. The dry run measures the difference rather than hiding
  it; the ORB edge, if any, may not survive it.
- **No live bars** on this login (error 354). A live feed would need a subscription change, which
  is out of scope.
- The shadow stops at the first verdict, so it will produce one evaluation outcome per arm, not a
  distribution. Four arms × one path is not a probability.
- One contract, one month, one regime, and the ORB arm is being tested after failing Jun–Sep and
  passing Nov–Dec — so this is a genuine out-of-sample check only if the rule is left alone.
- The roll is decided by volume, but the *next* contract's volume is itself from the delayed feed;
  a late roll would price expiry-week liquidity.
- Costs are assumptions ($0.37/$0.25 base), not quotes from a prop firm.
