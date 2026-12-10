#pragma once
// Shadow-test bookkeeping: when a signal could actually be known, and which bar price was
// available before a deadline. Pure functions, so the timing rules can be tested without a
// clock or a broker.
//
// The point of this file is the distinction the backtest conflates: a bar's close is only
// knowable at the END of its interval, and a live process only sees it after the feed's delay.
// A fill at "the close of the 15:09 bar" therefore needs a price that does not exist until
// 15:10:00, which is at or past the firm's deadline.
#include "Arms.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace algo::shadow {

// A signal as the live process would see it: the trigger bar's own close, stamped with the
// earliest instant the process could have acted on it.
struct Signal {
    bool ok{false};
    std::int64_t trigger_ts{};    // bar that carried the breakout / the entry minute
    std::int64_t bar_end_ts{};    // when that bar's close existed
    std::int64_t decision_ts{};   // bar_end + feed delay: earliest instant the signal is knowable
    double decision_price{};      // the trigger bar's close: the latest price known at decision_ts
    std::string why;              // why no signal, when ok == false
};

// Most common positive gap between consecutive bars. 60 for 1-minute data, 300 for 5-minute.
inline std::int64_t infer_interval_s(const std::vector<arms::Bar> &bars) {
    std::map<std::int64_t, int> hist;
    for (std::size_t i = 1; i < bars.size(); ++i) {
        const std::int64_t d = bars[i].ts - bars[i - 1].ts;
        if (d > 0 && d <= 3600)
            ++hist[d];
    }
    std::int64_t best = 60;
    int best_n = -1;
    for (const auto &[d, n] : hist)
        if (n > best_n) {
            best = d;
            best_n = n;
        }
    return best;
}

inline const arms::Bar *bar_at(const std::vector<arms::Bar> &bars, std::int64_t ts) {
    auto it = std::lower_bound(bars.begin(), bars.end(), ts,
                               [](const arms::Bar &b, std::int64_t t) { return b.ts < t; });
    return (it != bars.end() && it->ts == ts) ? &*it : nullptr;
}

// lag_s is the feed delay measured from bar close to receipt. lag_s == 0 means the process saw
// the completed bar the instant it closed, which is already optimistic.
inline Signal evaluate(const std::vector<arms::Bar> &bars, const arms::Leg &leg,
                       std::int64_t interval_s, std::int64_t lag_s) {
    Signal s;
    if (!leg.traded) {
        s.why = leg.skip.empty() ? "no trade" : leg.skip;
        return s;
    }
    const arms::Bar *b = bar_at(bars, leg.entry_ts);
    if (!b) {
        s.why = "entry bar missing from the session";
        return s;
    }
    s.ok = true;
    s.trigger_ts = leg.entry_ts;
    s.bar_end_ts = leg.entry_ts + interval_s;
    s.decision_ts = s.bar_end_ts + lag_s;
    s.decision_price = b->close;
    return s;
}

// The last bar whose CLOSE existed at or before the deadline. This is what a flatten order
// could actually be priced from; it is one interval earlier than the bar the backtest uses,
// which takes the close of the bar straddling the deadline.
inline const arms::Bar *last_bar_complete_by(const std::vector<arms::Bar> &bars,
                                             std::int64_t deadline_ts, std::int64_t interval_s) {
    const arms::Bar *best = nullptr;
    for (const auto &b : bars)
        if (b.ts + interval_s <= deadline_ts)
            best = &b;
    return best;
}

// The bar the offline runner uses to flatten: the last one starting at or before the deadline.
inline const arms::Bar *last_bar_started_by(const std::vector<arms::Bar> &bars,
                                            std::int64_t deadline_ts) {
    const arms::Bar *best = nullptr;
    for (const auto &b : bars)
        if (b.ts <= deadline_ts)
            best = &b;
    return best;
}

// How long after the deadline a backtest flatten price becomes knowable. Zero or negative means
// the price existed in time; positive means the modelled exit is not executable as written.
inline std::int64_t flatten_price_lag_s(std::int64_t bar_ts, std::int64_t interval_s,
                                        std::int64_t deadline_ts) {
    return bar_ts + interval_s - deadline_ts;
}

inline double adverse_side(double price, double level, bool is_long) {
    // Positive when the executable price is worse than the level for the trade.
    return is_long ? (price - level) : (level - price);
}

} // namespace algo::shadow
