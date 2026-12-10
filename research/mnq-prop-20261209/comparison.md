# 1-minute vs 5-minute on the 69 shared sessions

Window 2026-06-16 → 2026-09-18, both series complete (0 missing minutes), same frozen arms, same costs.

| Arm | Traded (1m/5m) | Net 1m base | Net 5m base | Δ | Net 1m stressed | Net 5m stressed | Worst 1m/5m | Max DD 1m/5m |
| --- | --- | ---: | ---: | ---: | ---: | ---: | --- | --- |
| monday | 13/13 | -43.62 | -43.62 | +0.00 | -92.50 | -92.50 | -102.24 / -102.24 | 509.96 / 508.68 |
| orb | 61/61 | -3,135.14 | -3,135.14 | +0.00 | -3,364.50 | -3,364.50 | -919.24 / -919.24 | 5,410.98 / 5,391.48 |
| combined | 63/63 | -3,489.12 | -3,489.12 | +0.00 | -3,726.00 | -3,726.00 | -919.24 / -919.24 | 5,549.46 / 5,504.46 |
| control | 69/69 | -1,211.56 | -1,211.56 | +0.00 | -1,471.00 | -1,471.00 | -102.24 / -102.24 | 1,856.90 / 1,856.14 |

## Ambiguous entry bars

| Arm | Entry bars (1m) | Spanning both levels (1m) | Entry bars (5m) | Spanning (5m) |
| --- | ---: | ---: | ---: | ---: |
| monday | 13 | 0 | 13 | 0 |
| orb | 61 | 0 | 61 | 0 |
| combined | 63 | 0 | 63 | 0 |
| control | 69 | 0 | 69 | 2 |

## Evaluation mode and breaches

| Arm | Res | Trades before verdict | Balance | Event | Verdict |
| --- | --- | ---: | ---: | --- | --- |
| monday | 1min | 13 | 49,956.38 | — | evaluating |
| monday | 5min | 13 | 49,956.38 | — | evaluating |
| orb | 1min | 18 | 49,365.18 | 2026-07-13T15:13:00Z | maximum loss limit breached |
| orb | 5min | 18 | 49,351.68 | 2026-07-13T15:10:00Z | maximum loss limit breached |
| combined | 1min | 11 | 49,263.86 | 2026-07-02T14:31:00Z | maximum loss limit breached |
| combined | 5min | 16 | 49,262.66 | 2026-07-09T19:50:00Z | maximum loss limit breached |
| control | 1min | 69 | 48,788.44 | — | evaluating |
| control | 5min | 69 | 48,788.44 | — | evaluating |

## Pass rule: when is a pass declared?

- **orb**: declared pass at `2026-11-19T21:09:00Z` on balance 53,043.90. First trade close reaching +$3,000: 2026-11-19T21:09:00Z on 2026-11-19 at 3,043.88 cumulative.
  - The two interpretations coincide to the second: the arm's day ends at the same bar that closes the winning trade, so there is no window in which a further trade could have been taken.
- **combined**: declared pass at `2026-11-20T21:09:00Z` on balance 53,462.60. First trade close reaching +$3,000: 2026-11-20T21:09:00Z on 2026-11-20 at 3,462.64 cumulative.
  - The two interpretations coincide to the second: the arm's day ends at the same bar that closes the winning trade, so there is no window in which a further trade could have been taken.
