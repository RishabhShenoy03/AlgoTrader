# Clock-aligned CRT (corrected)

- Bucket mode: minutes from declared UTC session start
- Source: CSV results/edge-search/crtclock/GC_15m_2011.csv (23621 bars); command: ./build/dev/algotrader crt-clock --instruments results/edge-search/crtclock/gc.inst.csv --data results/edge-search/crtclock/GC_15m_2011.csv --quantity 1 --fee 2.50 --slippage-bps 2 --max-hold-hours 4 --utc-session-schedule research/edge-search/calendars/CMEGlobex_GC_sessions_utc.csv --buckets 0:240,240:240,480:240,720:240,960:240 --output results/edge-search/crtclock/runs/2011-base
- Multiplier 100.00, tick 0.10, quantity 1.00
- Costs (assumption): 2.50 per side, 2 bps slippage
- Cutoff: none

| Metric | Value |
| --- | ---: |
| Candles built | 1290 |
| Incomplete candles | 8 |
| Duplicate timestamps | 0 |
| Off-grid timestamps | 0 |
| Candle pairs examined | 1024 |
| Setups taken | 181 |
| Skipped: double-sided sweep | 160 |
| Skipped: close outside the range | 425 |
| Skipped: missing entry bar | 0 |
| Skipped: position already open | 18 |
| Skipped: gap beyond target/stop | 0 |
| Skipped: slipped entry at/beyond level | 1 |
| Skipped: cutoff | 0 |
| Skipped: hold would cross a session | 98 |
| Trades | 181 |
| Wins | 76 |
| Gross P&L before slippage | -3400.00 |
| Slippage | -13140.00 |
| Fees | -905.00 |
| Net P&L | -17445.00 |
| Start notional (1 contract x price x multiplier) | 142040.00 |
| Max drawdown, realised trades only | 15.28% |
| Gap-through-stop trades | 0 |
| Ambiguous (stop+target same bar) | 0 |

Equity here is **realised trade P&L on a fixed notional**, not an account balance: no margin, no mark-to-market and no cash interest are modelled.
