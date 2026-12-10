# One-minute MNQ sample for the expired Jun/Sep 2026 contracts

Free, read-only pulls. No purchase, no subscription change, no order, sampler untouched.
The five-minute Jun–Oct results are preserved untouched in `arms-jun-oct-preserved/`.

## 1. What was pulled

| Series | con_id | expiry | request | bars | first → last (UTC) |
| --- | --- | --- | --- | ---: | --- |
| MNQ Jun-2026 | 770561201 | 2026-06-18 | `1 min`, `1 W`, end `20260619-23:00:00`, extended hours | 4,140 | 2026-06-15 22:00 → 06-18 20:59 |
| MNQ Sep-2026 (a) | 793356225 | 2026-09-18 | `1 min`, `1 M`, end `20260721-22:00:00` | 31,260 | 2026-06-18 22:00 → 07-21 20:59 |
| MNQ Sep-2026 (b) | 793356225 | 2026-09-18 | `1 min`, `1 M`, end `20260821-22:00:00` | 30,360 | 2026-07-22 22:00 → 08-21 20:59 |
| MNQ Sep-2026 (c) | 793356225 | 2026-09-18 | `1 min`, `1 M`, end `20260921-22:00:00` | 27,360 | 2026-08-23 22:00 → 09-18 20:59 |
| MNQ Sep-2026 (patch) | 793356225 | 2026-09-18 | `1 min`, `2 D`, end `20260722-22:00:00` | 2,760 | 2026-07-20 22:00 → 07-22 20:59 |

All requests used `--extended-hours` (useRTH=0) and the same account/client as before. Chunk
boundaries dropped one session (2026-07-22); the patch pull restores it, and the builder
de-duplicates overlapping timestamps. A 5-minute patch (`5 D` to `20260624-22:00:00`) was also
pulled so the two resolutions cover exactly the same sessions.

**Final series** (`stitch-jun-sep-manifest.json`):

| Resolution | File | Rows | Sessions complete | Missing minutes | sha256 |
| --- | --- | ---: | ---: | ---: | --- |
| 1-minute | `bars/mnq-stitched-jun-sep-1min.csv` | 94,500 | **69 / 69** | **0** | `35b81189bad4f304c2f61380647486581aa42805aa399412b30cb35ca5cb0ff9` |
| 5-minute | `bars/mnq-stitched-jun-sep-5min.csv` | 18,900 | **69 / 69** | **0** | `486b931600f50b8ce764136ef6e82599b8fb48384c480d35e22c7acf1193fe90` |

94,500 = 66 regular sessions × 1,380 + 3 early closes (2026-06-19, 07-03, 09-07) × 1,140.
Session schedule: `schedule/stitched-jun-sep-sessions.csv`, built from CME hours + the 2026
holiday calendar, not from the bars.

## 2. Roll decisions for the one-minute series

- **Jun → Sep: by availability, not by volume.** The Jun contract's last bar is 2026-06-18
  20:59Z and the Sep contract's first is 2026-06-18 22:00Z; no session in this data has both
  contracts trading, so no crossover can be computed. The seam is session **2026-06-19**
  (Juneteenth, 12:00 CT early close). Recording that honestly matters: a volume rule cannot be
  claimed where the overlap is empty.
- **Sep → Dec** was decided earlier from volumes: Dec first exceeded Sep on 2026-09-15 (4.08×),
  confirmed 2026-09-16 (7.75×), applied **2026-09-17** — two sessions before the Sep expiry.
  That seam lies outside this window.

## 3. Results on the 69 shared sessions

Identical arms, identical costs, both resolutions complete on exactly the same sessions.

| Arm | Trades 1m/5m | Net 1m | Net 5m | Δ | Stressed 1m/5m | Worst | Max DD 1m/5m |
| --- | --- | ---: | ---: | ---: | --- | ---: | --- |
| Monday long | 13/13 | −43.62 | −43.62 | 0.00 | −92.50 / −92.50 | −102.24 | 509.96 / 508.68 |
| Cash-open ORB | 61/61 | −3,135.14 | −3,135.14 | 0.00 | −3,364.50 / −3,364.50 | −919.24 | 5,410.98 / 5,391.48 |
| Combined | 63/63 | −3,489.12 | −3,489.12 | 0.00 | −3,726.00 / −3,726.00 | −919.24 | 5,549.46 / 5,504.46 |
| Control | 69/69 | −1,211.56 | −1,211.56 | 0.00 | −1,471.00 / −1,471.00 | −102.24 | 1,856.90 / 1,856.14 |

**Resolution changes nothing about the trades**: the same 206 entries, the same exits, P&L equal
to the cent, in base and stressed costs. It changes the mark-to-market path (DD by $1–45) and,
for the combined arm, the breach date.

## 4. Ambiguous entry bars

| Arm | Entry bars | Spanning both levels at 1m | at 5m |
| --- | ---: | ---: | ---: |
| Monday | 13 | 0 | 0 |
| ORB | 61 | 0 | 0 |
| Combined | 63 | 0 | 0 |
| Control | 69 | 0 | **2** |

Under the default `stop_only` policy the two spanning bars are irrelevant, because the stop is
tested first either way. They bite only under `ignore_both`, and there the resolutions diverge:

| Arm | 1-minute | 5-minute |
| --- | ---: | ---: |
| Monday (ignore_both) | −51.62 | −73.62 |
| Control (ignore_both) | −972.06 | −860.06 |

So: the **default convention is resolution-stable on this window; the alternative is not** (a
$112 swing on the control). Any claim resting on `ignore_both` needs 1-minute data.

## 5. Breaches and continuity

| Arm | Res | Trades before verdict | Balance | Breach | Verdict |
| --- | --- | ---: | ---: | --- | --- |
| Monday | both | 13 | 49,956.38 | — | still evaluating |
| ORB | 1m | 18 | 49,365.18 | **2026-07-13 15:13Z** | maximum loss limit breached |
| ORB | 5m | 18 | 49,351.68 | 2026-07-13 15:10Z | breached |
| Combined | 1m | 11 | 49,263.86 | **2026-07-02 14:31Z** | breached |
| Combined | 5m | 16 | 49,262.66 | 2026-07-09 19:50Z | breached |
| Control | both | 69 | 48,788.44 | — | still evaluating |

Both resolutions fail the same two arms; the final balances agree within $14, but the **breach
instants differ** — by 3 minutes for the ORB and by a week for the combined arm (11 vs 16 trades
before it). The reason is structural: the equity sits on the threshold (49,265.52) for weeks, so
a finer intrabar extreme tips it earlier. A breach *date* from this sample is not a stable
quantity; the breach *outcome* is.

**Missing sessions and continuity:** none in this window — 69/69 sessions complete at both
resolutions, so each simulated evaluation runs unbroken from 2026-06-16 to 2026-09-18. The
earlier Jun–Oct five-minute window had 3 missing sessions (2026-06-19, 06-22, 06-23); those are
now filled at 5-minute, which is why the matched pair has none. No evaluation above crosses a
gap, so no continuity caveat applies to these numbers — but the earlier `arms-jun-oct` numbers
did, and they remain preserved as run.

## 6. The pass rule: why 15:33Z, and what the docs actually say

**Why the EOD-only simulation stamped a pass at 2026-11-20 15:33Z (09:33 CT).** It was a bug in
the runner, not the rules layer. `prop_arms` fed the simulator only the bars inside a trade, so
the trading-day roll fired on the next bar it saw — the following session's 09:30 CT entry —
rather than at the day boundary. The day's P&L was correct; the timestamp and the trailing-MLL
update were late. Two fixes: feed the flat part of every session, and close each day explicitly
at the firm's own cutoff. The pass now stamps **2026-11-19T21:09:00Z = 15:09 CT**, the bar that
closes the winning trade.

| Run | Before | After |
| --- | --- | --- |
| ORB pass | 2026-11-20 15:33Z (09:33 CT) | **2026-11-19 21:09Z (15:09 CT)**, balance 53,043.88 |
| Combined pass | 2026-11-24 15:44Z | **2026-11-20 21:09Z (15:09 CT)**, balance 53,462.60 |

**Official language.** The documentation establishes the *measure* and the *loss* timing, and
nothing about the moment a pass is recognised:

- MLL: "The Maximum Loss Limit (MLL) is the lowest point your account balance is allowed to
  reach. If your balance hits it **at any point during the trading day, including on unrealized
  P&L**, your account is liquidated immediately." — help.topstep.com 8284204, retrieved
  2026-12-09.
- Profit target: "The net profit you need to make in order to pass… **Earn $3,000 and your
  balance is $53,000**." — 8284197. That is a balance measure, not an intraday-equity one.
- Consistency: "Your single best day of profit must stay at or below 55% of your Profit Target…
  Formula: Best Day Profit ÷ Total Profit." — 8284208.

No page states whether the pass is declared intraday, at the trade close, or at the end of the
trading day. **So the timing is modelled as an uncertainty, not as a rule:**

| Interpretation | When | Effect on these arms |
| --- | --- | --- |
| EOD-only (implemented) | at the firm's 15:10 CT day end | pass at 15:09 CT on the crossing day |
| Intraday at trade close | the instant the balance crosses | same instant, same balance |

They coincide here **to the second** because each arm takes at most one trade per session and
that trade is the day's last action: there is no window between the crossing and the day end in
which another trade could be taken. The difference would only appear for a strategy with more
than one trade after the crossing; none exists in these arms. That is a property of the
strategies, not of the simulator.

## 7. Research vs evaluation, and what a pass is not

Research-mode P&L (§3) and evaluation-mode outcomes (§5) are reported separately and are not
comparable: evaluation mode stops when the account passes or breaches, so it sees 11–18 of the
61–69 trades. On this window evaluation mode **fails** both breakout arms and reaches no verdict
on the Monday arm or the control.

A simulated pass is not a payout. Activation fees, funded-account rules, payout eligibility,
payout caps and their fees are not modelled by this repository at all.

## 8. Limitations

- 69 sessions, one contract pair, one regime (a summer drawdown in the Nasdaq complex). The ORB
  loses about $3.1k here and made about $5.1k in November–December; neither is an edge.
- 1-minute data resolves the entry bar, not the order of trades inside the minute: the
  conservative-but-not-universal `stop_only` convention still applies, and the tests show the
  alternatives differ.
- No bid/ask at any date (delayed GC quotes only), so fills remain trade prices plus an assumed
  cost.
- The Jun→Sep seam has no volume evidence; it is a contract change, not a decision.
- Breach dates move with resolution; only their outcome is stable.

## 9. Reproduce

```sh
export LD_LIBRARY_PATH=/home/rish/.local/share/algotrader/build-deps/usr/lib/aarch64-linux-gnu
cd research/mnq-prop-20261209
python3 build_stitch_1min.py          # rebuilds both matched series + the schedule
python3 compare_resolutions.py        # comparison.md, the tables above

R=research/mnq-prop-20261209
for res in 1min 5min; do for arm in monday orb combined control; do
  for mode in research evaluation; do for cost in base stressed; do
    ./build/dev/prop_arms --config configs/prop-topstep-50k.conf \
      --bars $R/bars/mnq-stitched-jun-sep-$res.csv \
      --schedule $R/schedule/stitched-jun-sep-sessions.csv \
      --arm $arm --mode $mode --cost $cost --out $R/arms-jun-sep-$res
done; done; done; done
```
