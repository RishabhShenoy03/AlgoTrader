# Clock-aligned CRT (corrected)

- Bucket mode: minutes from declared UTC session start
- Source: CSV results/edge-search/crtclock/GC_15m_2019.csv (23201 bars); command: ./build/dev/algotrader crt-clock --instruments results/edge-search/crtclock/gc.inst.csv --data results/edge-search/crtclock/GC_15m_2019.csv --quantity 1 --fee 2.50 --slippage-bps 2 --max-hold-hours 4 --utc-session-schedule research/edge-search/calendars/CMEGlobex_GC_sessions_utc.csv --buckets 0:240,240:240,480:240,720:240,960:240 --output results/edge-search/crtclock/runs/2019-base
- Multiplier 100.00, tick 0.10, quantity 1.00
- Costs (assumption): 2.50 per side, 2 bps slippage
- Cutoff: none

| Metric | Value |
| --- | ---: |
| Candles built | 1270 |
| Incomplete candles | 18 |
| Duplicate timestamps | 0 |
| Off-grid timestamps | 0 |
| Candle pairs examined | 998 |
| Setups taken | 207 |
| Skipped: double-sided sweep | 136 |
| Skipped: close outside the range | 417 |
| Skipped: missing entry bar | 0 |
| Skipped: position already open | 13 |
| Skipped: gap beyond target/stop | 1 |
| Skipped: slipped entry at/beyond level | 1 |
| Skipped: cutoff | 0 |
| Skipped: hold would cross a session | 75 |
| Trades | 207 |
| Wins | 85 |
| Gross P&L before slippage | -1470.00 |
| Slippage | -13210.00 |
| Fees | -1035.00 |
| Net P&L | -15715.00 |
| Start notional (1 contract x price x multiplier) | 128500.00 |
| Max drawdown, realised trades only | 12.79% |
| Gap-through-stop trades | 0 |
| Ambiguous (stop+target same bar) | 0 |

Equity here is **realised trade P&L on a fixed notional**, not an account balance: no margin, no mark-to-market and no cash interest are modelled.
