# MNQ receipt-time review (2026-12-31)

This review is research, not permission to arm or submit orders. The paper runner remains
read-only/disarmed by default. No subscription or order was placed. The source snapshot is
`feature/prop-firm-simulator` at `734175944f4093bb2e4382b1fc8935d6a28978d9`; live Pi
outputs may be newer and were not independently accessed.

## Data decision

For a future top-of-book receipt-time study, investigate IBKR CME Real-Time L1, then verify
eligibility and the exact charge in the user's Client Portal. IBKR's pricing page lists
USD 1.55/month for non-professional CME L1; account classification and other requirements
are not verified here. IBKR says a funded live account and a subscription are necessary to
share real-time data to its paper user. Simultaneous live/paper sessions on different devices
have sharing restrictions. API permissions and the actual `marketDataType` callback must be
checked; a subscription label alone is not evidence that a received quote is live.

* https://www.interactivebrokers.com/en/pricing/market-data-pricing.php
* https://www.interactivebrokers.com/support/faq/content/market-data-considerations-paper-trading-1136176599
* https://www.interactivebrokers.com/docs/market-data/market-data-users
* https://www.interactivebrokers.com/en/trading/papertrader-delayed-data.php

IBKR lists US futures delayed data as 10 minutes. A fresh local receipt timestamp only says
when the process received a quote; it does not independently establish the exchange event
time. Require valid two-sided, on-grid quotes, a live type, receipt freshness, and separate
bid/ask timestamps in any future production adapter. Do not use historical bar closes as
quotes or infer execution from a quote. Broker paper fills are simulated and may differ from
live execution.

## What the committed shadow signals do and do not show

Nine ORB prospective signal rows for 11–24 December are present at the pinned commit (the
21st had no ORB trade). Their reported trigger-bar-start to first-held delays were 673–1215 s,
median 852 s. These were retrospective signal records: the trigger bar close was already
old when held. Signed trigger-close minus breakout-level values, adjusted for trade side,
were +31.50, +24.75, +22.75, -3.50, +6.75, -33.25, -0.25, +11.75, -0.75 points.
Three exceed +15 points, including the mixed-contract 15 December reconstruction; two of
the other eight exceed it. **This is not a calculation of which receipt-time entries passed
the 15-point quote cap.** The live bid/ask at decision time is not in these rows, and the
trigger close is not a decision-time quote or fill. Decision timestamps also need a full
causal-prefix audit; see below. Do not select or tune the 15-point threshold on this sample.

The 15 December record remains a flagged March-contract reconstruction, not a clean original
forward run. Report it separately. The shadow ledger's simulated results do not evaluate
the v2 receipt-time strategy or prove a positive edge. Later uncommitted Pi sessions and
quotes were not available here.

## Causality and execution readiness

The previous `signal_from_received` used `arms::plan` on whatever bars had arrived and
assigned the trigger's arrival as the decision time. `arms::plan` accepts even one opening
range bar; a missing range or pre-trigger minute could change the breakout and a late
prerequisite could arrive after the trigger. The runner now requires one completed bar for
each minute from the range start through the trigger, one contract, no duplicate/off-grid
bars in that interval, and uses the latest receipt in that prefix as the decision time.
This is a conservative gate; an incomplete prefix produces no signal rather than guessing.
The historical shadow reports were not regenerated and need independent re-audit.

The entry gate also rejects future signal/quote timestamps, non-finite prices and off-grid
bid/ask prices. These changes are not a live order test. Read-only connectivity, real IBKR
order lifecycle, persistent quote provenance, separately timestamped bid/ask, exchange-time
freshness, stop acknowledgement/rejection, OCA partial-fill semantics, and reconnect with
real broker events remain unverified. A broker stop can slip and is not a loss ceiling.
Maintain the AAPL external-holding reconciliation, operator halt, kill switch, and explicit
paper account verification; do not enable orders as part of this review.

## Next forward experiment

Before collecting live quotes, freeze the existing v2 parameters and provenance. Record each
candidate and skip, earliest full-prefix decision receipt, contract, effective market-data
type, bid/ask and receipt times, spread, gate reasons, and limit intent; never retroactively
replace a missing quote or infer a fill from OHLC. Monitor drift, delayed/missing data and
independent collector health. Compare eligible/skipped candidates with the original shadow
and the predeclared control, including and excluding the reconstructed session. Keep an
untouched later evaluation period; 24 sessions are a feasibility sample, not proof of edge.
Calculate P&L only from a separately specified simulation or broker paper fills with costs,
and label them accordingly. A future order trial requires a separate user approval.
