# Edge search, experiment 5 (overnight premium, fixed notional), pre-registration

Date: 2026-12-01. Written after experiment 4's development stage and before any experiment-5 run.

## Why a second look at the same development period is being taken, and what is not changing

Experiment 4 sized the overnight arms at a fixed 100 shares. Over 2000 to 2015 SPY traded between
$68 and $212, so the fixed-dollar cost per side ($1.50) ranged from 0.7 to 2.2 bps and the primary
statistic (bps per trade) was dominated by the sizing choice rather than the signal. That is a
design error in the cost model, disclosed here. **Nothing about the signal changes:** the rule is
still "buy the official close, sell the next official open, every session, no filter". The
development period is re-used for this one correction only; the evaluation period (2016-01-01 to
2026-06-30) has not been looked at and is run once, only if development passes.

## Sizing and costs (per side)

- Position = floor($50,000 / previous close) shares, re-computed every session.
- Commission: IBKR Fixed US stocks, $0.005 per share, minimum $1.00 per order, maximum 1% of trade
  value ([IBKR stock commissions](https://www.interactivebrokers.com/en/pricing/commissions-stocks.php),
  retrieved 2026-12-01; exchange/regulatory pass-throughs are inside Fixed except the SEC fee on
  sells, about 0.0028% of value, which is added on the sell side).
- Slippage: base half a cent per share at the auction; stress 2 cents per share.
- No dividend credit (ex-dividend gaps bias the overnight leg down; conservative). No interest on
  the daytime cash (both legs are compared on the same basis).

## Arms

O1 SPY overnight, O2 QQQ overnight, exactly as experiment 4. Reported alongside: intraday leg,
close-to-close buy-and-hold, by-year table, and the overnight share of total return.

## Failure criteria

Development (2000-01-03 to 2015-12-31): fail if mean net bps per night ≤ 0; or t < 2.0; or net
without the 5 best nights ≤ 0; or the intraday leg's mean net bps ≥ the overnight leg's.
Evaluation (2016-01-01 to 2026-06-30), run once: fail if mean net bps ≤ 0; or < 50% of the
development mean; or stress-cost net ≤ 0 in both stages. Both arms are judged separately.

## Declared interpretation limits

A pass means the overnight share of index return persisted through mid-2026 net of retail
auction costs on a $50k clip. It does not establish capacity, and MOC/MOO fills at the official
prints are assumed, which is accurate for small size in SPY/QQQ auctions but is an assumption.
If a pass occurs the next step is a 60-session shadow log comparing IBKR's MOC/MOO fills on the
paper account with the official prints, before any sizing decision.
