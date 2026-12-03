# Prop-firm simulation (rules layer)

A configurable evaluation-and-funded accounting layer that sits **beside** the broker adapter
and the strategy. It reads a versioned rules file, consumes chronological fills and marks, and
reports the threshold, breach, session, contract and pass/fail state that a prop firm would
apply. It places no orders and cannot reach a broker.

## What this is not

- **IBKR is not the prop firm.** An IBKR paper account is a brokerage simulation; it has no
  profit target, no trailing maximum loss, no consistency rule and no payout. Nothing here
  describes a paper account as funded.
- **This is not Topstep's platform.** It is a local model of *published* rules, with the
  ambiguities listed below. Platform behaviour (arming, flattening mechanics, fills) is theirs,
  not ours.
- **Passing an evaluation is not a payout.** The funded phase is modelled separately and only
  as far as the published numbers allow.

## Rules recorded: Topstep $50K Trading Combine (standard, trailing EOD)

Retrieved **2026-12-01** from the official help centre and pricing page:

| Parameter | Value | Source |
| --- | --- | --- |
| Starting balance | $50,000 (buying power, not risk capital) | 8284197 |
| Profit target | $3,000 | 8284197 |
| Maximum Loss Limit (MLL) | $2,000, i.e. a $48,000 floor | 8284197, 8284204 |
| MLL movement | Trails the **end-of-day balance**, never moves down; locks at the starting balance ($50,000) | 8284204 |
| Breach measure | Monitored in real time; **realised and unrealised P&L both count** | 8284204 |
| Consistency | Best day at or below 55% of the profit target; exceeding it raises the target | 8284197, 8284208 |
| Best-day recommendation | Below $1,650 on 50K | 8284197 |
| Minimum trading days | 2 | 8284197 |
| Time limit | None | 8284197 |
| Max position | 5 mini or 50 micro, 10:1, per account | 8284197 |
| Daily loss limit | Optional, $1,000 on 50K when bought; not a rule violation | 8284197 |
| Trading day | 17:00 CT to 15:10 CT next calendar day; flat by 15:10 CT; avoid new entries after 15:08 CT; Friday close 15:10 CT, reopen Sunday 17:00 CT | 8284197 |
| Fees | $50K Combine $85–$95/month depending on path/promo; reset fee in that order (confirm at checkout) | topstep.com pricing, help centre |
| After passing | Activation fee $149 on the Standard path (free on no-activation-fee paths); XFA has no profit target, MLL carries over | 8284197, help centre |
| Funded payouts | XFA Standard: 5 winning days of $150+, request up to 50% of balance, cap $2,000 (50K); 90/10 split | payout policy, XFA parameters |
| Automation | Custom bots allowed via the TopstepX/ProjectX API ($29/mo), subject to no-HFT and no-VPS/VPN/remote-server order flow; **live funded accounts cannot use the API** | TopstepX API Access |

**Ambiguities and account-type caveats, recorded rather than resolved:**

- The consistency text says "55% of Profit Target" while its formula says
  "Best Day ÷ Total Profit". Both are implemented (`percent_of_profit_target`,
  `percent_of_total_profit`); the configuration chooses, no default is assumed.
- A **static-MLL** $50K product exists (Topstep Labs). `mll_mode = static` models it; the
  standard Combine is `trailing_eod`.
- Fees, reset costs and activation differ by purchase path and promotions; the config takes
  them as inputs instead of encoding them.
- "Balance" in firm documentation is the account measure they monitor, not cash available to
  lose: the $2,000 MLL is the loss limit on a $50,000 nominal account.
- DST is not inferred: `session_utc_offset_minutes` is an explicit input (-360 CST, -300 CDT).
  A bar series spanning a DST change needs two runs or a corrected offset.

## Independent review (2026-12-03) and fixes

Reviewed against the code and the tests, not against the help centre (which was not reachable
in the reviewing session; the rule figures above remain DeepSeek's reading of 2026-12-01 and
should be re-verified, in particular the consistency percentage, which has been published as 50%
as well as 55%). Correct as implemented: equity = balance + unrealised; real-time breach on the
adverse intrabar extreme; EOD trailing threshold that never falls and locks at the start balance;
contract cap in traded units; per-side fees; daily-loss lock as non-fatal; consistency uplift;
minimum days; forced flatten; verdict finality. Three defects were fixed with regression tests:

1. **DST.** A fixed UTC offset put the 15:10 flatten and the 17:00 day roll one hour off for
   about eight months a year. `session_tz = America/Chicago` now uses the tz database; the old
   fixed offset remains the default for backwards compatibility (`test_session_tz_handles_dst`).
2. **Runner/simulator divergence.** `prop_sim` marked a position active even when the rules layer
   refused the fill (after 15:08, after a verdict, over the cap). It now consults the simulator's
   position and reports refused entries.
3. **Range anchor.** The runner's "opening range" started at the Globex open (17:00 CT); an
   initial balance is the cash open. `--range-open-minute` (default 510 = 08:30 CT) is explicit.

A tz-aware Python port of the simulator (`scripts/monday_ib_backtest.py`) is used for the
multi-start evaluations and is checked by `tests/monday_ib_tests.py`.

## Interface

```cpp
algo::prop::Rules rules = algo::prop::load_rules("configs/prop-topstep-50k.conf");
algo::prop::Simulator sim(rules, first_timestamp);
sim.fill(ts, /*buy=*/true, 1, 20000.0);
sim.mark(ts, 20010.0);                 // bar close -> equity
sim.extremes(ts, high, low);           // intrabar breach, conservative ordering
sim.finish(last_timestamp);            // final day
auto s = sim.status();                 // balance, equity, mll, best day, verdict
```

`Rules` carries the firm's numbers (thresholds, consistency mode, contract cap, session window,
costs, funded payout terms). `FundedAccount` is a separate object: it counts winning days and
reports payout eligibility — deliberately not reachable from `Simulator`.

## Runner

```sh
./build/dev/prop_sim --config configs/prop-topstep-50k.conf \
  --bars OHLC.csv --out results/prop-sim --contracts 1 --range-minutes 60 --target-r 2
```

Bars: `timestamp,open,high,low,close` with UTC ISO timestamps. Strategy: 60-minute opening
range from the session open, one entry per session on a break of the range, stop at the
opposite edge, target at 2R by default, no re-entry. Outputs `events.csv`, `summary.md`, and
the resolved rules/source line. `results/` is gitignored, so runs stay local.

## Bar-data convention (documented, conservative)

A bar cannot say whether its high or low printed first. For an open position the **adverse
extreme is assumed first**, so an unrealised loss can breach the threshold even if the bar
closed better. A stop that gaps fills at the bar's open, worse than its trigger; entry slippage
is charged in the adverse direction. Both are tested. A bar that breaks both sides of the
opening range is skipped rather than resolved arbitrarily.

## Data feasibility for MNQ/NQ

- **Nothing local.** No MNQ/NQ instrument row or bar file exists under `instruments/`,
  `examples/` or `results/`. The only intraday dataset is GC Dec-2026 15m extended-hours bars
  (3,956 bars, 43 sessions) used by the overnight CRT work.
- **Contract identity is the blocker.** The adapter resolves contracts by `con_id` from the
  catalogue; there is no CLI that resolves a symbol to a `con_id`, and guessing one is
  forbidden. A first pull needs the MNQ/NQ contract details read from TWS (contract month,
  con_id, multiplier 2, tick 0.25 for MNQ) written into a catalogue row.
- **Resolution.** A 60-minute opening range is coarse at 15m (4 bars/hour); 1–5 minute bars are
  needed to bound intrabar ordering, and 1-minute bars would still leave the high/low order
  ambiguous inside each minute — the conservative rule above is the answer, not more data.
- **IBKR paper data** on this login: delayed (type 3) works for futures; live type 1 returns
  error 354; historical bars work and the extended-hours flag is proven. Bar collection is
  read-only and can run without any order permission.
- **Roll treatment** is unmodelled: none of the local series is a continuous front-month
  contract, so any multi-month test must either use a single expiry or build a roll series and
  document it.

## Connecting to a prop platform (later, not now)

The IBKR adapter **cannot** submit to Topstep: different broker, different API, different
account. A future integration would use the TopstepX/ProjectX REST + WebSocket API: separate
subscription, API key per profile, no sandbox (a Practice account is the test bed), no VPS/VPN
order flow, no live-funded API, and HFT prohibitions. That work is out of scope here and no
credentials, purchases or enrolments were made.

## Remaining work

1. Seed an MNQ/NQ catalogue row from TWS contract details (read-only), then pull 1–5 minute bars
   with `useRTH=0` for a declared test window.
2. Feed those bars through `prop_sim`; compare pass/fail and threshold path against a manual
   reading of the same rules.
3. Model commissions/fees from an actual schedule rather than assumptions (0.37/0.25 now).
4. Only if a prop platform subscription is ever authorized: map the rules layer's flatten and
   kill conditions onto that API, and keep IBKR out of the order path entirely.
