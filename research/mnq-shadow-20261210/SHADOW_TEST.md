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
