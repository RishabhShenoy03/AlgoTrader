# Clock-aligned CRT (corrected)

- Bucket mode: minutes from declared UTC session start
- Source: CSV results/edge-search/crtclock/GC_15m_2017.csv (23426 bars); command: ./build/dev/algotrader crt-clock --instruments results/edge-search/crtclock/gc.inst.csv --data results/edge-search/crtclock/GC_15m_2017.csv --quantity 1 --fee 2.50 --slippage-bps 2 --max-hold-hours 4 --utc-session-schedule research/edge-search/calendars/CMEGlobex_GC_sessions_utc.csv --buckets 0:240,240:240,480:240,720:240,960:240 --output results/edge-search/crtclock/runs/2017-base
- Multiplier 100.00, tick 0.10, quantity 1.00
- Costs (assumption): 2.50 per side, 2 bps slippage
- Cutoff: none

| Metric | Value |
| --- | ---: |
| Candles built | 1280 |
| Incomplete candles | 13 |
| Duplicate timestamps | 0 |
| Off-grid timestamps | 0 |
| Candle pairs examined | 1010 |
| Setups taken | 196 |
| Skipped: double-sided sweep | 137 |
| Skipped: close outside the range | 428 |
| Skipped: missing entry bar | 0 |
| Skipped: position already open | 17 |
| Skipped: gap beyond target/stop | 0 |
| Skipped: slipped entry at/beyond level | 1 |
| Skipped: cutoff | 0 |
| Skipped: hold would cross a session | 73 |
| Trades | 196 |
| Wins | 100 |
| Gross P&L before slippage | 9680.00 |
| Slippage | -11760.00 |
| Fees | -980.00 |
| Net P&L | -3060.00 |
| Start notional (1 contract x price x multiplier) | 115140.00 |
| Max drawdown, realised trades only | 3.28% |
| Gap-through-stop trades | 0 |
| Ambiguous (stop+target same bar) | 0 |

Equity here is **realised trade P&L on a fixed notional**, not an account balance: no margin, no mark-to-market and no cash interest are modelled.
