# Clock-aligned CRT (corrected)

- Bucket mode: minutes from declared UTC session start
- Source: CSV results/edge-search/crtclock/GC_15m_2014-11.csv (1810 bars); command: ./build/dev/algotrader crt-clock --instruments results/edge-search/crtclock/gc.inst.csv --data results/edge-search/crtclock/GC_15m_2014-11.csv --quantity 1 --fee 2.51 --slippage-bps 0.25 --max-hold-hours 4 --utc-session-schedule research/edge-search/calendars/CMEGlobex_GC_sessions_utc.csv --buckets 0:240,240:240,480:240,720:240,960:240 --output results/edge-search/crtclock/runs/2014-11-tick
- Multiplier 100.00, tick 0.10, quantity 1.00
- Costs (assumption): 2.51 per side, 0.25 bps slippage
- Cutoff: none

| Metric | Value |
| --- | ---: |
| Candles built | 100 |
| Incomplete candles | 3 |
| Duplicate timestamps | 0 |
| Off-grid timestamps | 0 |
| Candle pairs examined | 77 |
| Setups taken | 16 |
| Skipped: double-sided sweep | 12 |
| Skipped: close outside the range | 23 |
| Skipped: missing entry bar | 0 |
| Skipped: position already open | 2 |
| Skipped: gap beyond target/stop | 0 |
| Skipped: slipped entry at/beyond level | 0 |
| Skipped: cutoff | 0 |
| Skipped: hold would cross a session | 5 |
| Trades | 16 |
| Wins | 5 |
| Gross P&L before slippage | -740.00 |
| Slippage | -320.00 |
| Fees | -80.32 |
| Net P&L | -1140.32 |
| Start notional (1 contract x price x multiplier) | 117110.00 |
| Max drawdown, realised trades only | 1.65% |
| Gap-through-stop trades | 0 |
| Ambiguous (stop+target same bar) | 0 |

Equity here is **realised trade P&L on a fixed notional**, not an account balance: no margin, no mark-to-market and no cash interest are modelled.
