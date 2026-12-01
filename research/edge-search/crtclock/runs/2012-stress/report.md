# Clock-aligned CRT (corrected)

- Bucket mode: minutes from declared UTC session start
- Source: CSV results/edge-search/crtclock/GC_15m_2012.csv (23425 bars); command: ./build/dev/algotrader crt-clock --instruments results/edge-search/crtclock/gc.inst.csv --data results/edge-search/crtclock/GC_15m_2012.csv --quantity 1 --fee 5 --slippage-bps 10 --max-hold-hours 4 --utc-session-schedule research/edge-search/calendars/CMEGlobex_GC_sessions_utc.csv --buckets 0:240,240:240,480:240,720:240,960:240 --output results/edge-search/crtclock/runs/2012-stress
- Multiplier 100.00, tick 0.10, quantity 1.00
- Costs (assumption): 5.00 per side, 10 bps slippage
- Cutoff: none

| Metric | Value |
| --- | ---: |
| Candles built | 1280 |
| Incomplete candles | 15 |
| Duplicate timestamps | 0 |
| Off-grid timestamps | 0 |
| Candle pairs examined | 1008 |
| Setups taken | 180 |
| Skipped: double-sided sweep | 163 |
| Skipped: close outside the range | 416 |
| Skipped: missing entry bar | 0 |
| Skipped: position already open | 8 |
| Skipped: gap beyond target/stop | 0 |
| Skipped: slipped entry at/beyond level | 18 |
| Skipped: cutoff | 0 |
| Skipped: hold would cross a session | 82 |
| Trades | 180 |
| Wins | 40 |
| Gross P&L before slippage | -100.00 |
| Slippage | -62010.00 |
| Fees | -1800.00 |
| Net P&L | -63910.00 |
| Start notional (1 contract x price x multiplier) | 157100.00 |
| Max drawdown, realised trades only | 40.75% |
| Gap-through-stop trades | 0 |
| Ambiguous (stop+target same bar) | 0 |

Equity here is **realised trade P&L on a fixed notional**, not an account balance: no margin, no mark-to-market and no cash interest are modelled.
