# MNQ data verification

Generated 2026-12-10T10:45:28Z by `verify_mnq.py`.

## 1-minute sample

- bars: 42315
- first: 2026-10-26T22:00:00Z
- last: 2026-12-08T21:59:00Z
- duplicates: 0
- out_of_order: 0
- bars_on_weekend: 0
- missing_total: 0
- unexpected_total: 0

## 5-minute sample

- bars: 17571
- first: 2026-09-09T22:00:00Z
- last: 2026-12-08T21:55:00Z
- duplicates: 0
- out_of_order: 0
- bars_on_weekend: 0
- missing_total: 0
- unexpected_total: 0

## Session detail (1-minute)

| trade date | expected | got | missing | unexpected | first | last | note |
| --- | ---: | ---: | ---: | ---: | --- | --- | --- |
| 2026-10-27 | 1380 | 1380 | 0 | 0 | 22:00:00Z | 20:59:00Z | regular |
| 2026-10-28 | 1380 | 1380 | 0 | 0 | 22:00:00Z | 20:59:00Z | regular |
| 2026-10-29 | 1380 | 1380 | 0 | 0 | 22:00:00Z | 20:59:00Z | regular |
| 2026-10-30 | 1380 | 1380 | 0 | 0 | 22:00:00Z | 20:59:00Z | regular |
| 2026-11-02 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-03 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-04 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-05 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-06 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-09 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-10 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-11 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-12 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-13 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-16 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-17 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-18 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-19 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-20 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-23 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-24 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-25 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-11-26 | 1140 | 1140 | 0 | 0 | 23:00:00Z | 17:59:00Z | 12:00 CT early close |
| 2026-11-27 | 1155 | 1155 | 0 | 0 | 23:00:00Z | 18:14:00Z | 12:15 CT early close |
| 2026-11-30 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-12-01 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-12-02 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-12-03 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-12-04 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-12-07 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |
| 2026-12-08 | 1380 | 1380 | 0 | 0 | 23:00:00Z | 21:59:00Z | regular |

## Cross-check: 1-minute aggregated to 5-minute

- overlapping 5-minute buckets: 8463
- OHLC mismatches: 0
- buckets only in 1-minute: 0
- bars only in 5-minute: 9108

## Liquidity

| series | bars | zero volume | flat OHLC | median volume | total volume |
| --- | ---: | ---: | ---: | ---: | ---: |
| front_1min | 42315 | 0.0% | 0.01% | 1468.0 | 113078170 |
| front_5min | 17571 | 0.01% | 0.01% | 6004.0 | 192466743 |
| deferred_1min | 42313 | 27.32% | 48.56% | 2.0 | 240282 |
| deferred_5min | 30231 | 44.58% | 53.11% | 1.0 | 353534 |

## Contract specificity (front Dec-2026 vs deferred Mar-2027, same minutes)

- common minutes: 42313
- identical closes: 0
- median close difference: -303.0
- range: -392.5 .. -225.5

## Probe coverage

| probe | bars | first | last | sessions | median bars/session | full sessions |
| --- | ---: | --- | --- | ---: | ---: | ---: |
| probe-1min | 1380 | 2026-12-07T23:00:00Z | 2026-12-08T21:59:00Z | 1 | 1380 | 1 |
| probe-1min-30d | 42313 | 2026-10-26T22:00:00Z | 2026-12-08T21:59:00Z | 31 | 1380 | 29 |
| probe-1min-dec-contract | 1380 | 2026-12-07T23:00:00Z | 2026-12-08T21:59:00Z | 1 | 1380 | 1 |
| probe-1min-front | 42315 | 2026-10-26T22:00:00Z | 2026-12-08T21:59:00Z | 31 | 1380 | 29 |
| probe-1min-jul | 15007 | 2026-06-05T18:26:00Z | 2026-07-14T20:59:00Z | 24 | 515 | 0 |
| probe-1min-jun | 5423 | 2026-04-21T15:47:00Z | 2026-05-28T20:59:00Z | 10 | 447 | 0 |
| probe-1min-old | 41391 | 2026-09-20T22:00:00Z | 2026-10-30T20:59:00Z | 30 | 1380 | 30 |
| probe-1min-older | 36604 | 2026-07-22T04:56:00Z | 2026-08-31T23:59:00Z | 30 | 1271 | 5 |
| probe-5min-6m | 30231 | 2026-06-15T00:00:00Z | 2026-12-08T21:55:00Z | 125 | 276 | 0 |
| probe-5min-front | 17571 | 2026-09-09T22:00:00Z | 2026-12-08T21:55:00Z | 64 | 276 | 0 |
