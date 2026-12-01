# Clock-aligned CRT (corrected)

- Bucket mode: minutes from declared UTC session start
- Source: CSV results/edge-search/crtclock/GC_15m_2018.csv (23568 bars); command: ./build/dev/algotrader crt-clock --instruments results/edge-search/crtclock/gc.inst.csv --data results/edge-search/crtclock/GC_15m_2018.csv --quantity 1 --fee 2.51 --slippage-bps 0.25 --max-hold-hours 4 --utc-session-schedule research/edge-search/calendars/CMEGlobex_GC_sessions_utc.csv --buckets 0:240,240:240,480:240,720:240,960:240 --output results/edge-search/crtclock/runs/2018-tick
- Multiplier 100.00, tick 0.10, quantity 1.00
- Costs (assumption): 2.51 per side, 0.25 bps slippage
- Cutoff: none

| Metric | Value |
| --- | ---: |
| Candles built | 1290 |
| Incomplete candles | 19 |
| Duplicate timestamps | 0 |
| Off-grid timestamps | 0 |
| Candle pairs examined | 1015 |
| Setups taken | 190 |
| Skipped: double-sided sweep | 134 |
| Skipped: close outside the range | 459 |
| Skipped: missing entry bar | 0 |
| Skipped: position already open | 16 |
| Skipped: gap beyond target/stop | 0 |
| Skipped: slipped entry at/beyond level | 0 |
| Skipped: cutoff | 0 |
| Skipped: hold would cross a session | 78 |
| Trades | 190 |
| Wins | 91 |
| Gross P&L before slippage | 4970.00 |
| Slippage | -3800.00 |
| Fees | -953.80 |
| Net P&L | 216.20 |
| Start notional (1 contract x price x multiplier) | 130530.00 |
| Max drawdown, realised trades only | 1.71% |
| Gap-through-stop trades | 0 |
| Ambiguous (stop+target same bar) | 1 |

Equity here is **realised trade P&L on a fixed notional**, not an account balance: no margin, no mark-to-market and no cash interest are modelled.
