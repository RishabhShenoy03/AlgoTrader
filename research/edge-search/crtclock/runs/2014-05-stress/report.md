# Clock-aligned CRT (corrected)

- Bucket mode: minutes from declared UTC session start
- Source: CSV results/edge-search/crtclock/GC_15m_2014-05.csv (2001 bars); command: ./build/dev/algotrader crt-clock --instruments results/edge-search/crtclock/gc.inst.csv --data results/edge-search/crtclock/GC_15m_2014-05.csv --quantity 1 --fee 5 --slippage-bps 10 --max-hold-hours 4 --utc-session-schedule research/edge-search/calendars/CMEGlobex_GC_sessions_utc.csv --buckets 0:240,240:240,480:240,720:240,960:240 --output results/edge-search/crtclock/runs/2014-05-stress
- Multiplier 100.00, tick 0.10, quantity 1.00
- Costs (assumption): 5.00 per side, 10 bps slippage
- Cutoff: none

| Metric | Value |
| --- | ---: |
| Candles built | 110 |
| Incomplete candles | 5 |
| Duplicate timestamps | 0 |
| Off-grid timestamps | 0 |
| Candle pairs examined | 83 |
| Setups taken | 13 |
| Skipped: double-sided sweep | 12 |
| Skipped: close outside the range | 34 |
| Skipped: missing entry bar | 0 |
| Skipped: position already open | 0 |
| Skipped: gap beyond target/stop | 0 |
| Skipped: slipped entry at/beyond level | 2 |
| Skipped: cutoff | 0 |
| Skipped: hold would cross a session | 6 |
| Trades | 13 |
| Wins | 3 |
| Gross P&L before slippage | -760.00 |
| Slippage | -3420.00 |
| Fees | -130.00 |
| Net P&L | -4310.00 |
| Start notional (1 contract x price x multiplier) | 129190.00 |
| Max drawdown, realised trades only | 3.34% |
| Gap-through-stop trades | 0 |
| Ambiguous (stop+target same bar) | 0 |

Equity here is **realised trade P&L on a fixed notional**, not an account balance: no margin, no mark-to-market and no cash interest are modelled.
