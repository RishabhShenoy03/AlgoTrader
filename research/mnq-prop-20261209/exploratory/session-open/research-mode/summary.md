# Prop-firm evaluation (simulated)

- Rules: topstep-50k-trading-combine v2026-12-01
- Source: help.topstep.com 8284197 / 8284204 / 8284208, topstep.com pricing; retrieved 2026-12-01
- Bars: research/mnq-prop-20261209/bars/mnq-front-1min-cst.csv (36735 bars, 27 sessions)
- Strategy: 60-minute initial balance from +0 min after the session open (17:00 CT), breakout entry, 2R target, 1 contract(s)

| Metric | Value |
| --- | ---: |
| Verdict | evaluation passed (funded phase is separate and not a payout) |
| Balance | 57009.3 |
| Realised | 7009.26 |
| Max loss threshold | 50000 |
| Trading days | 26 |
| Best day | 1830.76 |
| Entries long/short | 15 / 11 |
| Exits stop/target/close | 11 / 11 / 4 |
| Skipped (both sides broke in one bar) | 0 |
| Skipped (breakout after the entry cutoff) | 0 |
| Skipped (evaluation already decided) | 0 |
| Entries refused by the rules layer | 0 |

Bar data cannot order intrabar extremes: an open position is judged on its adverse
extreme first, and a stop that gaps fills at the bar open, worse than the trigger.
This is a simulation of published rules, not the firm's platform, and not a payout.
