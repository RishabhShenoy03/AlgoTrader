# Frozen: MNQ experiment at 303d2fb (+2 audit fixes)

Written from the files on disk after the audit. Inputs, manifests and every run's
`run.csv` are hashed so a later change is visible.

## Inputs

| File | Bytes | sha256 |
| --- | ---: | --- |
| `bars/mnq-stitched-jun-sep-1min.csv` | 4990219 | `35b81189bad4f304c2f61380647486581aa42805aa399412b30cb35ca5cb0ff9` |
| `bars/mnq-stitched-jun-sep-5min.csv` | 996980 | `486b931600f50b8ce764136ef6e82599b8fb48384c480d35e22c7acf1193fe90` |
| `bars/mnq-stitched-jun-sep-1min-liq.csv` | 4994068 | `1d88fb263738342e85e2327077cf948cdfc1677d0c45190dd5f71a6a749416e1` |
| `bars/mnq-stitched-jun-sep-5min-liq.csv` | 997710 | `c47501de79ff3243b6f92f256eba7b7db2af984fdc1ab8ca0d5e9731d443a4d2` |
| `schedule/stitched-jun-sep-sessions.csv` | 4943 | `c688bb8f69146094edde5ce5c6bd6fbc0e37cb2d8271b52959ffee76424b35aa` |
| `bars/mnq-2026-12-1min-raw.csv` | 2520790 | `f7b9ae8560c95ba00242eb83b2d5fb8cc126a9b79403318caf131b3072d2e5c3` |
| `../../configs/prop-topstep-50k.conf` | 1709 | `6656c15d29b3ecfa33efd11a7dac67feb11ea4fffc92e003120549e8f559adcb` |

## Runs

| Run | Trades | Net | sha256(run.csv) |
| --- | ---: | ---: | --- |
| `arms-jun-sep-1min/monday` | 13 | -43.62 | `94c80dc2547f4ee5…` |
| `arms-jun-sep-1min/orb` | 61 | -3,135.14 | `82034d99d21cde0d…` |
| `arms-jun-sep-1min/combined` | 63 | -3,489.12 | `8c70f1fd154ca97d…` |
| `arms-jun-sep-1min/control` | 69 | -1,211.56 | `04196b733ded043f…` |
| `arms-jun-sep-5min/monday` | 13 | -43.62 | `4ad56207a0002fb6…` |
| `arms-jun-sep-5min/orb` | 61 | -3,135.14 | `cab13bf73848f039…` |
| `arms-jun-sep-5min/combined` | 63 | -3,489.12 | `d78f09b22745ad70…` |
| `arms-jun-sep-5min/control` | 69 | -1,211.56 | `8000d91ff715fa05…` |
| `arms-jun-sep-liq-1min/monday` | 13 | -43.62 | `94c80dc2547f4ee5…` |
| `arms-jun-sep-liq-1min/orb` | 62 | -3,010.38 | `a1961faedc4c1891…` |
| `arms-jun-sep-liq-1min/combined` | 64 | -3,364.36 | `30c3e3bdc4faa34b…` |
| `arms-jun-sep-liq-1min/control` | 69 | -1,311.56 | `236b13d3774e48c4…` |
| `arms-jun-sep-liq-5min/monday` | 13 | -43.62 | `4ad56207a0002fb6…` |
| `arms-jun-sep-liq-5min/orb` | 62 | -3,010.38 | `405afbdccc9d529b…` |
| `arms-jun-sep-liq-5min/combined` | 64 | -3,364.36 | `92612f15102e5c38…` |
| `arms-jun-sep-liq-5min/control` | 69 | -1,311.56 | `20873d9e3a4b56ae…` |
| `arms/monday` | 6 | -13.44 | `45904bebb1a9bb49…` |
| `arms/orb` | 24 | 5,139.74 | `0376e4e04550cab6…` |
| `arms/combined` | 25 | 4,349.50 | `c3fc16827de72e0f…` |
| `arms/control` | 27 | 239.52 | `39a3405ab2a40103…` |

Run directories `arms-jun-sep-1min-prefix/`, `arms-jun-sep-5min-prefix/` and
`arms-jun-oct-preserved/` hold the pre-audit outputs and are deliberately not listed here.

## Manifests

- `stitch-jun-sep-manifest.json` `3a16ec4e5bc819e8…`
- `stitch-jun-sep-manifest-liq.json` `2859da95c8119eb1…`
- `stitch-manifest.json` `e76408dd854f0f73…`
- `manifest.json` `fabc40393ea7a175…`
