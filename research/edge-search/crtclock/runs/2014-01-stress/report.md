# Clock-aligned CRT (corrected)

- Bucket mode: minutes from declared UTC session start
- Source: CSV results/edge-search/crtclock/GC_15m_2014-01.csv (1929 bars); command: ./build/dev/algotrader crt-clock --instruments results/edge-search/crtclock/gc.inst.csv --data results/edge-search/crtclock/GC_15m_2014-01.csv --quantity 1 --fee 5 --slippage-bps 10 --max-hold-hours 4 --utc-session-schedule research/edge-search/calendars/CMEGlobex_GC_sessions_utc.csv --buckets 0:240,240:240,480:240,720:240,960:240 --output results/edge-search/crtclock/runs/2014-01-stress
- Multiplier 100.00, tick 0.10, quantity 1.00
- Costs (assumption): 5.00 per side, 10 bps slippage
- Cutoff: none

| Metric | Value |
| --- | ---: |
| Candles built | 105 |
| Incomplete candles | 2 |
| Duplicate timestamps | 0 |
| Off-grid timestamps | 0 |
| Candle pairs examined | 81 |
| Setups taken | 17 |
| Skipped: double-sided sweep | 17 |
| Skipped: close outside the range | 30 |
| Skipped: missing entry bar | 0 |
| Skipped: position already open | 2 |
| Skipped: gap beyond target/stop | 0 |
| Skipped: slipped entry at/beyond level | 0 |
| Skipped: cutoff | 0 |
| Skipped: hold would cross a session | 2 |
| Trades | 17 |
| Wins | 4 |
| Gross P&L before slippage | 1990.00 |
| Slippage | -4420.00 |
| Fees | -170.00 |
| Net P&L | -2600.00 |
| Start notional (1 contract x price x multiplier) | 120450.00 |
| Max drawdown, realised trades only | 2.16% |
| Gap-through-stop trades | 0 |
| Ambiguous (stop+target same bar) | 0 |

Equity here is **realised trade P&L on a fixed notional**, not an account balance: no margin, no mark-to-market and no cash interest are modelled.
