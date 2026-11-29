# CRT session schedule

`crt-clock --hold-within-session --session-schedule FILE` requires an explicit,
predeclared schedule in America/New_York time. The schedule must be prepared
independently from future observed price bars, using the applicable venue's
published schedule and holiday/early-close information. It does not discover or
verify exchange hours and is not an exchange calendar.

CSV header and example (illustrative only; not GC trading hours):

```
date,start_minute,end_minute
2026-01-05,570,960
2026-01-06,570,780
```

Minutes after local midnight define a same-day [start,end) window. Multiple
rows can represent breaks. A position is eligible only if the entire requested
holding duration fits in one declared window, determined at entry without
consulting later bars. A missing date is an error; missing data while a position
is open stops the run. Runs still reject cross-session candle pairs and cannot
model overnight holding or verify holiday schedules automatically. DST change
days and windows spanning midnight are unsupported for this filter.

The old future-bar-availability filter and its zero-trade result are superseded.
Changing to this schedule filter changes the experiment; predeclare the schedule
and retain its source and hash before running. No data was rerun here.

## Overnight sessions (opt-in)

`--utc-session-schedule FILE` uses a different, explicit format. Times are
canonical UTC, inclusive start and exclusive end; session IDs must be unique.
The schedule must be ordered, non-overlapping and independently sourced. Every
input bar must fall in a declared window. Unknown hours must not be inferred
from observed prices. Example only (not a verified exchange calendar):

```csv
session_id,start_utc,end_utc
example,2026-01-05T23:00:00Z,2026-01-06T22:00:00Z
```

In this mode `--buckets` is required and specifies offsets in minutes from
each session's UTC start. Thus `0:240,240:240,480:240,720:240,960:240`
declares five consecutive four-hour candles; it does not create a sixth candle
from the remaining three hours of a 23-hour session. UTC endpoints must be
derived from the venue's local-date schedule using a timezone database; their
offset changes at DST. The runner accepts explicit UTC instants and does not
verify that the schedule matches exchange hours, holiday rules, or the venue.

Only complete adjacent candles in the same declared session can pair. The
configured maximum holding period must fit entirely inside that session,
determined without looking at future price bars. Missing bars while holding
still fail the run; no liquidation at the break is invented. The runner rejects
duplicate, out-of-order or off-grid bars, and bars outside the declared
sessions. Schedule, data and rules should be frozen and hashed before a run.
`--hold-within-session` and the local-day schedule cannot be combined with
this mode. This remains an offline simulation, with no roll, margin,
mark-to-market, or live order support.
