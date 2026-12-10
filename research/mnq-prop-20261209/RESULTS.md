> **Correction (see `AUDIT.md` §6).** The arm numbers below were produced with a deadline
> offset of 1339 minutes (15:19 CT), ten minutes past the firm's 15:10 deadline, so the
> rules layer closed those trades instead of the arm. The corrected runs are in `AUDIT.md`:
> ORB +5,139.74, combined +4,349.50, Monday and control unchanged. This file is kept as the
> record of what was reported at the time; its run outputs remain in git at `efa0e08`.

# Results: MNQ arms on the 2026-11-02 → 2026-12-08 sample

Predeclaration: `PREDECLARATION.md` (committed as `cb0d74b`, before `prop_arms` existed).
Exploratory runs preserved unchanged: `exploratory/{session-open,cash-open}/{research-mode,evaluation-mode}/`.
Everything here is a plumbing and descriptive observation on 27 in-sample sessions. Nothing is
an edge, and nothing here is a payout.

## 1. Correction: 30 and 22 were both wrong

| Claim | Correction |
| --- | --- |
| "30 reported sessions" | The 1-minute file holds **31 trade-date buckets** (2026-10-27 → 2026-12-08); 30 are complete and the first is clipped. |
| "the runs cover 22 CST sessions" | The CST input has **27 trade dates**: 26 complete + 2026-11-02 partial (1,320 of 1,380 bars). |

The split exists because the rules file carries one UTC offset (-360). Consequences for the arms:

| Trade dates | Bars | Used by the arms? | Reason |
| --- | --- | --- | --- |
| 2026-10-27, 10-28, 10-29, 10-30 | 1,380 each (CDT) | **no** | they live in `bars/mnq-front-1min-cdt.csv`; running them under a -360 offset would mis-time every session by an hour |
| 2026-11-02 | 1,320 | yes | partial: the CST slice starts at 00:00Z, one hour into the session; the 09:30 CT entry is present |
| 2026-11-26 | 1,140 | yes | 12:00 CT halt |
| 2026-11-27 | 1,155 | yes | 12:15 CT close |
| 24 regular dates | 1,380 | yes | — |

`prop_arms` iterates the 31-row schedule and reports `no bars:4` — those are exactly the four
CDT dates, skipped because the input file does not contain them.

## 2. Event ordering: what the review found

The concern was real, and it existed in two places.

**`Simulator` + `prop_sim`.** In `prop_sim`, after an entry the exit block ran on the *entry bar
itself* using that bar's full `high`, so a breakout entry could be credited with a target that
printed before the fill. Fixed: `pos.entry_ts` is recorded and the target may not trigger on the
entry bar. The stop may, and does — a stop inside the entry bar is the worse case and is kept.

**`Arms.hpp`** (new, and the only place the policy now lives, so it can be tested):

1. On the entry bar the **stop may trigger, the target may not**.
2. On later bars the **adverse extreme is assumed first** (stop before target).
3. A stop that gaps fills at the bar open, worse than the trigger; entry slippage is adverse.
4. Both edges broken in one bar ⇒ session skipped and counted.

`tests/arms_tests.cpp` (21 checks) proves it: a bar whose high is above the target but whose low
is above the stop does **not** exit at the target, and exits at the stop on the next bar instead;
a bar that trades through the stop exits at the stop, not at the bar low; a missing entry bar is a
skip; an early close moves the deadline and a bar after it is ignored.

Two further harness defects were found by the reconciliation check and fixed:

- Exits were sent only for bars strictly after entry, so a stop **on the entry bar** never
  reached the rules layer and left a phantom position. The exit is now applied unconditionally.
- The rules layer fired its own 15:10 CT flatten *before* the arm's exit, closing the trade and
  letting the exit fill open a new opposite position. The arm now exits at **15:09 CT**, one
  minute inside the firm's deadline. This is a harness fix, not a parameter choice: the
  predeclared 15:10 rule is the firm's, and every arm's exit sits inside it.

Every one of the 16 runs now reconciles (`50000 + Σ net == rules-layer balance`, to the cent).

## 3. Exploring first, then declaring

The two breakout anchors were already run before this test, on the same sessions:

| Exploratory arm | Trades | Net | Where |
| --- | ---: | ---: | --- |
| Session-open initial balance (+0 min, 17:00 CT) | 26 | +$7,009 | `exploratory/session-open/` |
| Cash-open initial balance (+930 min, 09:30 ET) | 24 | +$5,154 | `exploratory/cash-open/` |

Both are kept, both are labelled exploratory, and they are **not** the test below. The arm
declared for this comparison is the **cash open**, on the definitional argument (an "initial
balance" is the first hour of the cash session), even though the session-open anchor made more
money. That choice is disclosed in the predeclaration; it is not a fresh out-of-sample result.

Rules that produced the exploratory numbers, for the record: 60-minute range, first bar beyond
either edge enters at that edge (bar open on a gap), stop at the opposite edge, 2R target, one
attempt per session, bidirectional, flatten at the session deadline, 1 micro contract, and at
that time no per-side slippage beyond 1 tick with a $0.62/side fee.

## 4. Results

All arms: 27 eligible sessions, 1 MNQ contract, entry long/short as declared, exit at stop,
target or the deadline. "Slip+forced" is the residual between gross and net after fees, so
`gross − slip − fees = net` reconciles exactly.

### Research mode (no liquidation; every trade taken), base costs

| Arm | Trades | Gross | Slip+forced | Fees | **Net** | Worst trade | Win rate | Max intraday MTM DD |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Monday long | 6 | $0.00 | $6.00 | $7.44 | **−$13.44** | −$102.24 | 33% | $434.60 |
| Cash-open 60-min ORB | 24 | $5,235.00 | $56.00 | $29.76 | **+$5,149.24** | −$465.24 | 58% | $1,398.46 |
| Combined | 25 | $4,418.50 | $30.00 | $31.00 | **+$4,357.50** | −$465.24 | 52% | $1,354.72 |
| Time-matched long control | 27 | $300.00 | $27.00 | $33.48 | **+$239.52** | −$102.24 | 37% | $547.78 |

### Research mode, stressed costs ($1.50/side, 3 ticks)

| Arm | Trades | Net | Worst trade | Max DD |
| --- | ---: | ---: | ---: | ---: |
| Monday long | 6 | −$36.00 | −$106.00 | $444.00 |
| Cash-open 60-min ORB | 24 | +$5,078.00 | −$468.00 | $1,413.50 |
| Combined | 25 | +$4,279.50 | −$468.00 | $1,366.00 |
| Control | 27 | +$138.00 | −$106.00 | $583.50 |

### Evaluation mode (firm rules; stops at pass or breach)

| Arm | Cost | Trades before verdict | Net | Balance | Threshold at event | Event |
| --- | --- | ---: | ---: | ---: | ---: | --- |
| Monday long | base | 6 | −$13.44 | $49,986.56 | $48,293.28 | none — still evaluating |
| Monday long | stressed | 6 | −$36.00 | $49,964.00 | $48,282.00 | none |
| ORB | base | 13 | +$3,049.38 | $53,049.38 | $50,000.00 | **pass 2026-11-20 15:33Z, equity $53,049.38** |
| ORB | stressed | 13 | +$3,011.50 | $53,011.50 | $50,000.00 | pass 2026-11-20 15:33Z, equity $53,011.50 |
| Combined | base | 14 | +$3,467.64 | $53,467.64 | $50,000.00 | **pass 2026-11-23 15:30Z, equity $53,467.64** |
| Combined | stressed | 14 | +$3,425.00 | $53,425.00 | $50,000.00 | pass 2026-11-23 15:30Z, equity $53,425.00 |
| Control | base | 27 | +$239.52 | $50,239.52 | $48,444.00 | none |

A pass here means "the configured rules would have been satisfied on this sample". **It is not a
payout.** Activation, funded-account rules, payout eligibility, payout caps and their fees are
**not modelled** by this repository at all — `FundedAccount` in `PropFirm.hpp` is a standalone
calculator that no run above uses.

Note the pass came on 2026-11-20 (ORB) and 2026-11-23 (combined): most of the window's profit was
banked before either verdict, and the verdict then froze the account, which is why evaluation-mode
trade counts (13, 14) are about half of research mode (24, 25).

## 5. Trade logs

Monday arm, research/base, all six trades:

| Session | Entry (UTC) | Exit (UTC) | Side | Entry fill | Exit fill | Exit | Net |
| --- | --- | --- | --- | ---: | ---: | --- | ---: |
| 2026-11-02 | 15:30 | 15:32 | long | 28,886.75 | 28,836.25 | stop | −$102.24 |
| 2026-11-09 | 15:30 | 15:52 | long | 27,835.75 | 27,935.25 | target | +$197.76 |
| 2026-11-16 | 15:30 | 15:45 | long | 27,383.50 | 27,483.00 | target | +$197.76 |
| 2026-11-23 | 15:30 | 15:43 | long | 27,011.75 | 26,961.25 | stop | −$102.24 |
| 2026-11-30 | 15:30 | 15:31 | long | 26,974.25 | 26,923.75 | stop | −$102.24 |
| 2026-12-07 | 15:30 | 15:43 | long | 26,590.75 | 26,540.25 | stop | −$102.24 |

Gross is exactly $0.00 by construction: two targets at +100 points (+$200 each) and four stops at
−50 points (−$100 each). Everything the arm "earned" gross was given back gross; the −$13.44 is
pure cost. Exit mix for the other arms: ORB 2 stop / 2 target / 20 deadline; combined 5 / 3 / 17;
control 17 stop / 10 target (it uses the Monday arm's 50/100 levels, so it hits them far more
often). Full logs: `arms/<arm>/<mode>/<cost>/trades.csv`, events in `events.csv` beside them.

## 6. Early closes

| Session | Exchange close | Arm deadline (15:09 CT rule) | What changed |
| --- | --- | --- | --- |
| 2026-11-26 | 12:00 CT (18:00Z) | **11:59 CT (17:59Z)** | 3h10m earlier than a regular session; ORB entered 10:11 CT, stopped 11:45 CT |
| 2026-11-27 | 12:15 CT (18:15Z) | **12:14 CT (18:14Z)** | ORB entered 10:44 CT, flattened at 18:14Z — exactly the moved deadline |

No Monday trade fell on an early-close day, so the Monday arm's deadline was never shortened in
this sample. That is luck of the calendar, not a property of the arm.

## 7. What the numbers say, and what they do not

- **The Monday arm is a plumbing check.** Six trades, gross exactly zero, net −$13.44. It also
  matches the Tuesday slice of the control **to the cent** (−$13.44 over 6 trades) while
  Wednesday is +$388.80 and Thursday −$211.20 — so this sample contains no Monday effect at all,
  and the arm's zero is not "a weak edge", it is "no signal".
- **The control is the honest baseline.** A long at 09:30 CT on every session makes +$239.52;
  the Monday filter removes that and lands at −$13.44.
- **The ORB result is in-sample and was seen before.** Its +$5,149 is the same rule on the same
  27 sessions that produced the exploratory +$5,154; the small difference is the one-minute
  earlier deadline and the entry-bar target fix. It is not evidence of an edge.
- **Stressed costs do not change the ranking** (ORB +$5,078, combined +$4,279.50), because the
  stop/target distances are 50–200 points and 2 extra ticks is noise against them.
- **The drawdown is large relative to the profit target**: $1,398 peak-to-trough on a $3,000
  target for ORB. With the trailing MLL locking at $50,000 once the account is in profit, a
  $1,398 pullback after a good day is enough to fail — which is exactly what the evaluation
  mode's `breach` path models, and it fired in an earlier build of this harness on 2026-11-03.

## 8. Data and roll

Available **without a purchase**, verified today:

| What | Coverage | Note |
| --- | --- | --- |
| 1-minute, Dec-2026 front month | 2026-10-26 → 12-08 (42,315 bars, 31 buckets) | complete sessions |
| 5-minute, Dec-2026 front month | **2026-06-11 → 12-08** (35,088 bars) | new pull; six months, the longest usable series here |
| Expired contracts (202606, 202609) | none | `ibkr-contract` returns error 200 — expired MNQ months are not resolvable on this login |
| Continuous (`CONTFUT`) | resolves to **the same con_id as the front month** (815824267) | not a stitched series; and a research series, not an orderable contract |

**Roll rule (recorded, not exercised).** Roll on the close of the first session where the next
quarterly's volume exceeds the front month's, confirmed over two consecutive sessions, and apply
it at the next session open. Justification: liquidity migrates before the last trade date, so the
expiry date is the wrong trigger; and a volume rule is observable point-in-time without hindsight.

**Overlap and seam.** The Dec-2026 and Mar-2027 series overlap for the whole 42,313-minute
window. Mar/Dec daily volume ratio runs 0.11% (2026-10-26) → 0.36% (2026-12-08) — rising, but
nowhere near 1.0. **The rule never fires inside this sample**: Dec is the front month throughout,
the sample ends ten days before its 2026-12-18 last trade date, and the actual seam (expected
around 2026-12-10 to 12-18) is unobserved. Any multi-contract history must be built forward from
here, recording which con_id owns each session.

**Price adjustment policy:** none for this sample (one contract). When the seam is stitched, use
**absolute prices and record the seam**; do not ratio- or difference-adjust across it, because the
prop rules are dollar thresholds and an adjusted series would misstate every $2,000/$3,000 test.

**Missing coverage:** no MNQ history before 2026-06-11 at any resolution; 1-minute exists only
inside a rolling 30-trading-day window; 2026-10-27…10-30 exist but only in the CDT file and were
not used.

## 9. Exact commands

```sh
export LD_LIBRARY_PATH=/home/rish/.local/share/algotrader/build-deps/usr/lib/aarch64-linux-gnu
cmake --build --preset dev -j 2
ctest --preset dev
./build/dev/arms_tests && ./build/dev/prop_firm_tests

R=research/mnq-prop-20261209
for arm in monday orb combined control; do
  for mode in research evaluation; do
    for cost in base stressed; do
      ./build/dev/prop_arms --config configs/prop-topstep-50k.conf \
        --bars $R/bars/mnq-front-1min-cst.csv \
        --schedule $R/schedule/cme-equity-index-sessions.csv \
        --arm $arm --mode $mode --cost $cost --out $R/arms
    done
  done
done
```

Data hashes are in `manifest.json`; the two raw series are
`bars/mnq-2026-12-1min-raw.csv` (42,315 bars) and `bars/mnq-2026-12-5min-raw.csv` (17,571 bars),
with the six-month 5-minute pull in `probe-5min-front-6m/bars.csv` (35,088 bars, 2026-06-11 →
2026-12-08).

## 10. Limitations and next sample

- 27 sessions, one contract, one volatility regime, and the window has been inspected repeatedly.
- The ORB arm is in-sample in the strongest sense: an earlier run of the same rule on the same
  sessions produced the number it is being compared against.
- Fills are trade prices: no spread, no queue, no partial fills. Costs are assumptions.
- The Monday arm has six observations; a 95% interval on a 33% win rate over six trades spans
  most of the unit interval. It cannot distinguish itself from noise in either direction.
- Evaluation mode stops at the verdict, so its P&L is not comparable to research mode's; the
  pass dates above are outcomes of one path, not a distribution.

**Next independent sample:** pull the 5-minute series for **2026-06-11 → 2026-10-26** (already
available, never used by any arm) and run the same four arms there as a held-out block, with the
roll rule evaluated at every session close so the seam is recorded when Dec takes over from
Mar-2027. Keep the arm definitions frozen exactly as in `PREDECLARATION.md`; if any parameter
moves, it belongs in a new predeclaration, not in this one.
