# Edge search, stage dev

Data `GCF_1h_730d_20261201T081934Z.csv` sha256 `a0a76c10744d2c762ef5eb9c2833628eae9d658fa343e02c1d47617634506941`; commit `0bd2692`; 314 trade dates 2024-07-15 to 2025-09-30; dropped {'off_grid': 25, 'jump_flagged': 37, 'hour_17': 9}

| Arm / cost | n | sum net $ | mean $ | t | win | net w/o top5 | max DD |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| W1_asia_long_18_to_02 [base] | 294 | -359.48 | -1.223 | -0.13 | 0.503 | -2969.88 | 3772.72 |
| W1_asia_long_18_to_02 [stress] | 294 | -1676.6 | -5.703 | -0.59 | 0.49 | -4264.6 | 4180.4 |
| W2_ny_short_08_to_16 [base] | 291 | -4065.72 | -13.972 | -1.11 | 0.45 | -7293.12 | 6567.12 |
| W2_ny_short_08_to_16 [stress] | 291 | -5369.4 | -18.452 | -1.47 | 0.44 | -8574.4 | 7064.4 |
| M1_mom_13_to_14 [base] | 296 | -2031.32 | -6.863 | -2.41 | 0.439 | -2656.72 | 2108.84 |
| M1_mom_13_to_14 [stress] | 296 | -3357.4 | -11.343 | -3.99 | 0.382 | -3960.4 | 3392.2 |
| M2_mom_16_to_close [base] | 292 | -741.64 | -2.54 | -0.97 | 0.459 | -1459.04 | 1030.44 |
| M2_mom_16_to_close [stress] | 292 | -2049.8 | -7.02 | -2.68 | 0.404 | -2744.8 | 2181.8 |
| C1_crt_1h [base] | 295 | -8333.4 | -28.249 | -2.93 | 0.431 | -10365.8 | 9196.32 |
| C1_crt_1h [stress] | 295 | -9655.0 | -32.729 | -3.39 | 0.427 | -11665.0 | 10410.6 |
| C1_crt_1h [crt2bps] | 295 | -10999.5 | -37.286 | -3.87 | 0.417 | -12988.0 | 11627.0 |
| C1_crt_1h [crt10bps] | 287 | -24652.5 | -85.897 | -8.65 | 0.307 | -26413.0 | 24652.5 |

## Controls

| C1_clock_long | 874 | 3750.92 | 4.292 | 0.9 | 0.534 | 1469.52 | 2351.64 |
| C1_clock_short | 874 | -11312.08 | -12.943 | -2.7 | 0.443 | -14176.48 | 12546.84 |
- **C1_random_direction**: `{"seeds": 500, "p5": -5666.4, "p50": -2049.4, "p95": 1756.68, "actual": -8333.4, "actual_percentile": 0.004}`
- **hour_of_day_table**: `[{"hour_et": 18, "n": 303, "mean_usd_long": -2.261, "t": -0.62}, {"hour_et": 19, "n": 303, "mean_usd_long": 0.713, "t": 0.28}, {"hour_et": 20, "n": 304, "mean_usd_long": 3.322, "t": 0.87}, {"hour_et": 21, "n": 304, "mean_usd_long": 1.385, "t": 0.27}, {"hour_et": 22, "n": 304, "mean_usd_long": 2.28, "t": 0.65}, {"hour_et": 23, "n": 297, "mean_usd_long": -1.094, "t": -0.39}, {"hour_et": 0, "n": 306, "mean_usd_long": 2.464, "t": 1.06}, {"hour_et": 1, "n": 304, "mean_usd_long": -2.674, "t": -0.78}, {"hour_et": 2, "n": 305, "mean_usd_long": 3.292, "t": 0.89}, {"hour_et": 3, "n": 304, "mean_usd_long": 9.576, "t": 1.96}, {"hour_et": 4, "n": 304, "mean_usd_long": 5.914, "t": 1.55}, {"hour_et": 5, "n": 305, "mean_usd_long": 3.833, "t": 1.12}, {"hour_et": 6, "n": 304, "mean_usd_long": 2.411, "t": 0.66}, {"hour_et": 7, "n": 304, "mean_usd_long": 4.49, "t": 1.37}, {"hour_et": 8, "n": 303, "mean_usd_`
- **exhaustive_8h_anchors**: `[{"start_et": 3, "dir": 1, "n": 294, "sum_net": 4069.52, "mean_net": 13.842, "t": 1.15, "rank": 1}, {"start_et": 4, "dir": 1, "n": 294, "sum_net": 3813.52, "mean_net": 12.971, "t": 1.04, "rank": 2}, {"start_et": 0, "dir": 1, "n": 296, "sum_net": 3760.68, "mean_net": 12.705, "t": 1.31, "rank": 3}, {"start_et": 5, "dir": 1, "n": 293, "sum_net": 3122.44, "mean_net": 10.657, "t": 0.85, "rank": 4}, {"start_et": 1, "dir": 1, "n": 295, "sum_net": 2855.6, "mean_net": 9.68, "t": 0.89, "rank": 5}, {"start_et": 20, "dir": 1, "n": 292, "sum_net": 2616.36, "mean_net": 8.96, "t": 0.86, "rank": 6}, {"start_et": 2, "dir": 1, "n": 294, "sum_net": 2231.52, "mean_net": 7.59, "t": 0.67, "rank": 7}, {"start_et": 6, "dir": 1, "n": 293, "sum_net": 2182.44, "mean_net": 7.449, "t": 0.6, "rank": 8}, {"start_et": 22, "dir": 1, "n": 289, "sum_net": 1887.12, "mean_net": 6.53, "t": 0.67, "rank": 9}, {"start_et": 8, "`
- **random_daily_anchor**: `{"seeds": 500, "p5": -6876.4, "p50": -1346.48, "p95": 4255.12, "W1_asia_long_18_to_02": {"actual": -359.48, "percentile": 0.628}, "W2_ny_short_08_to_16": {"actual": -4065.72, "percentile": 0.208}}`
- **buy_and_hold_1mgc**: `{"from": 2419.3, "to": 3886.8, "pnl": 14675.0}`
