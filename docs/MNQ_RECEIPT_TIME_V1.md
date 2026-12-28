# MNQ receipt-time paper experiment — rules v1 (FROZEN, superseded by v2 before any evaluation)

Frozen 2026-12-28, before any forward evaluation. Superseded the same day by version 2
(`docs/MNQ_RECEIPT_TIME_V2.md`) after review: entry rules are unchanged; the protective stop
became a broker-held stop order and overfills are booked and flagged rather than refused. No
signal has been evaluated under v1, so nothing was tuned against a result. Version `receipt-time-v1`. No performance has
been computed under these rules; there is no result to tune against. Changes require a new
version and a new freeze, and the previous version stays on record.

## Why this is a separate experiment

The retrospective result (the frozen ORB arm) assumes an entry **at the breakout level** using
bars that, in real time, arrive about 11 minutes late. This experiment makes the decision at the
instant the delayed bar is **received**, and judges the entry against the quote available then.
A trade exists only if the market is still near the level at that moment. It is expected to
trade far less often, and it is not a test of the retrospective number.

## Data

* Signal: 1-minute bars as delivered by the delayed feed, first-seen receipt only
  (`observed_utc`); a bar counts only once received.
* Entry price reference: a **live** top-of-book quote (IBKR market data type 1) with a local
  receipt time. Delayed (3), delayed-frozen (4) or frozen (2) quotes are **not** accepted as a
  timely quote; neither is a bar close.
* With only delayed data available, every signal is skipped with `no timely live quote`. The
  experiment cannot run until live CME L1 data is available to the paper account.

## Entry rules

A signal (ORB breakout: 08:30–09:30 CT range, long or short, unchanged arm parameters) is
eligible only if, at the receipt instant:

1. the quote is live, two-sided, and its receipt age ≤ `stale_cutoff_s` (proposed 5 s);
2. spread ≤ `max_spread_ticks` (proposed 2 ticks = 0.50 points);
3. the touch has not moved beyond the level by more than `max_entry_points` (proposed 15) —
   for a long, `ask − level ≤ 15`; for a short, `level − bid ≤ 15`. Outside that, no trade;
4. the session is inside the entry window (proposed 13:30–19:00 UTC).

Order: **limit at the touch** — ask for a long, bid for a short — quantity 1, one order per arm
and session (`client_key …:entry`). Never a market order at entry.

If the order is not filled within `entry_timeout_s` (proposed 60 s) the remainder is cancelled;
any partial fill stands and is managed.

## Exit rules

From the fill price: stop at 50 points against, target at 2R (100 points). Exits are evaluated on
each received **live** quote while no exit is already working:

* stop breach → market exit for the whole position, tag `exit-stop`;
* target touch → limit exit at the target, tag `exit-target`;
* session deadline (15:09 CT, or one minute before an early close) → any working exit is
  cancelled, then a market exit for the whole position, tag `exit-flatten`; retried once if
  rejected, then the runner halts.

At most one exit order may be working. Every exit is sized from the position at submission and
may never exceed it.

## Safety rules

* Disarmed by default; nothing is sent unless the operator arms it.
* Kill switch stops **new entries** only; protective exits and the flatten still run.
* A position that flips sign, an execution larger than its order, a broker that is not ready, a
  halted engine, a reverse position or an unverifiable position **halts the runner** and engages
  the kill switch. The engine itself refuses to book an overfill.
* The protective stop is runner-side (no resting stop order at the broker, because `OrderType`
  has no stop). If quotes stop arriving, the stop cannot fire — a documented gap.

## Parameters (proposed, pending operator approval)

| parameter | value |
| --- | --- |
| quantity | 1 contract |
| max position | 1 contract |
| max order notional | 70,000 USD |
| max daily loss (realised + open) | 300 USD |
| stale cutoff | 5 s |
| max spread | 2 ticks |
| max entry move from level | 15 points |
| entry timeout | 60 s |
| entry window | 13:30–19:00 UTC |

## Status

Disarmed. No live data (IBKR error 354 without a subscription). No orders have been sent.
