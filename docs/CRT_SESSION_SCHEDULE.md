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
