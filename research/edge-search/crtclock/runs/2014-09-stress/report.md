# Clock-aligned CRT (corrected)

- Bucket mode: minutes from declared UTC session start
- Source: CSV results/edge-search/crtclock/GC_15m_2014-09.csv (1587 bars); command: ./build/dev/algotrader crt-clock --instruments results/edge-search/crtclock/gc.inst.csv --data results/edge-search/crtclock/GC_15m_2014-09.csv --quantity 1 --fee 5 --slippage-bps 10 --max-hold-hours 4 --utc-session-schedule research/edge-search/calendars/CMEGlobex_GC_sessions_utc.csv --buckets 0:240,240:240,480:240,720:240,960:240 --output results/edge-search/crtclock/runs/2014-09-stress
- Multiplier 100.00, tick 0.10, quantity 1.00
- Costs (assumption): 5.00 per side, 10 bps slippage
- Cutoff: none

| Metric | Value |
| --- | ---: |
| Candles built | 87 |
| Incomplete candles | 2 |
| Duplicate timestamps | 0 |
| Off-grid timestamps | 0 |
| Candle pairs examined | 67 |
| Setups taken | 15 |
| Skipped: double-sided sweep | 11 |
| Skipped: close outside the range | 27 |
| Skipped: missing entry bar | 0 |
| Skipped: position already open | 2 |
| Skipped: gap beyond target/stop | 0 |
| Skipped: slipped entry at/beyond level | 1 |
| Skipped: cutoff | 0 |
| Skipped: hold would cross a session | 5 |
| Trades | 15 |
| Wins | 2 |
| Gross P&L before slippage | -540.00 |
| Slippage | -3900.00 |
| Fees | -150.00 |
| Net P&L | -4590.00 |
| Start notional (1 contract x price x multiplier) | 128850.00 |
| Max drawdown, realised trades only | 3.56% |
| Gap-through-stop trades | 0 |
| Ambiguous (stop+target same bar) | 0 |

Equity here is **realised trade P&L on a fixed notional**, not an account balance: no margin, no mark-to-market and no cash interest are modelled.
