# Edge search, stage dev3, 15-minute bars

Data `GC_15m_bars.csv` sha256 `33bcc8cd80cdb5465220c9f4b3c59323cf0447510c226ba8e54c050d6238c6aa`; commit `fb38a24`; 2429 trade dates 2010-07-01 to 2019-12-31; excluded 36; dropped {'jump_flagged': 1}

| Arm / cost | n | sum net $ | mean $ | t | win | net w/o top5 | max DD |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| B1_gc_intraday_momentum_1300_to_1330 [base] | 2317 | -6504.64 | -2.807 | -6.21 | 0.423 | -7155.04 | 6504.64 |
| B1_gc_intraday_momentum_1300_to_1330 [stress] | 2317 | -16884.8 | -7.287 | -16.13 | 0.29 | -17512.8 | 16884.8 |

## Controls

- **B1_random_sign**: `{"seeds": 500, "p5": -10892.64, "p50": -9006.64, "p95": -7304.64, "actual": -6504.64, "actual_percentile": 0.992}`
- **buy_and_hold_1mgc**: `{"from": 1243.0, "to": 1520.2, "pnl": 2772.0}`
