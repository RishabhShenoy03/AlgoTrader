#pragma once
// What a shadow process could know, and when.
//
// Three different times exist for every bar and they must never be conflated:
//   market_ts    the exchange's own label for the interval (what the bar describes)
//   observed_utc the wall-clock instant this process first saw the bar in a completed pull
//   (nominal)    an ESTIMATE of market_ts + feed delay; a calculation, never an observation
//
// A decision may only use bars whose observed_utc is at or before the decision instant. A bar's
// close is a stale price by the time it is received, so it can price a retrospective reference or
// show that a signal existed - it cannot price an execution.
#include "Arms.hpp"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace algo::shadow {

struct ObservedBar {
    std::int64_t market_ts{};    // the bar's own timestamp, as reported by the venue/adapter
    std::int64_t observed_utc{}; // wall clock when this process first saw it
    double open{}, high{}, low{}, close{};
    std::string contract;        // con_id or symbol, so a roll is visible
    int origin{0};               // 0 = the session's own feed, >0 = an auxiliary feed
};

// The bars a process holds at one instant, plus how stale the newest of them is.
struct View {
    std::vector<ObservedBar> bars; // observed_utc <= at
    bool any{false};
    std::int64_t latest_market_ts{};
    std::int64_t latest_observed_utc{};
    double latest_close{};
    std::int64_t staleness_s{}; // at - latest_market_ts
};

inline View view_at(const std::vector<ObservedBar> &bars, std::int64_t at) {
    View v;
    for (const auto &b : bars) {
        if (b.observed_utc > at)
            continue;
        if (!v.any || b.market_ts >= v.latest_market_ts) {
            v.latest_market_ts = b.market_ts;
            v.latest_observed_utc = b.observed_utc;
            v.latest_close = b.close;
        }
        v.bars.push_back(b);
        v.any = true;
    }
    v.staleness_s = v.any ? (at - v.latest_market_ts) : 0;
    return v;
}

// Signed excess of a price over a level, from the trade's point of view: positive is adverse,
// negative is favourable. A difference that is merely large is not adverse - direction decides.
inline double signed_adverse(double price, double level, bool is_long) {
    return is_long ? (price - level) : (level - price);
}

struct Replay {
    bool range_ready{false};
    std::int64_t range_ready_utc{}; // receipt instant that completed the range
    double range_high{}, range_low{};
    bool signal{false};
    std::int64_t signal_utc{};      // receipt instant the signal became knowable
    std::int64_t trigger_market_ts{};
    double trigger_close{};         // newest price the process held at that moment
    std::string why;
};

// Replay a session's observations in the order they were received. Nothing is used before its
// observed_utc, so the range is complete only when its last bar has actually arrived, and a
// breakout can only be detected on a bar already delivered.
inline Replay replay_session(const std::vector<ObservedBar> &obs, const arms::SessionInfo &s,
                             const arms::ArmParams &p, std::int64_t interval_s) {
    Replay r;
    std::vector<ObservedBar> sorted = obs;
    std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) {
        return a.observed_utc != b.observed_utc ? a.observed_utc < b.observed_utc
                                                : a.market_ts < b.market_ts;
    });

    const std::int64_t dl = arms::deadline_ts(s, p);
    const std::int64_t r_start = s.open_ts + p.range_start * 60;
    const std::int64_t r_end = r_start + p.range_minutes * 60;
    std::vector<ObservedBar> known;
    known.reserve(sorted.size());

    for (const auto &b : sorted) {
        known.push_back(b);
        if (!r.range_ready && p.breakout) {
            int have = 0;
            double rh = -1e300, rl = 1e300;
            for (const auto &k : known)
                if (k.market_ts >= r_start && k.market_ts < r_end) {
                    ++have;
                    rh = std::max(rh, k.high);
                    rl = std::min(rl, k.low);
                }
            const int need = static_cast<int>((r_end - r_start) / interval_s);
            if (have >= need) {
                r.range_ready = true;
                r.range_ready_utc = b.observed_utc;
                r.range_high = rh;
                r.range_low = rl;
            }
            continue;
        }
        if (!r.range_ready && !p.breakout) {
            r.range_ready = true;
            r.range_ready_utc = b.observed_utc;
        }
        if (!r.range_ready)
            continue;
        if (b.market_ts > dl)
            continue;
        if (p.breakout) {
            if (b.market_ts < r_end)
                continue;
            const bool up = b.high > r.range_high, down = b.low < r.range_low;
            if (up == down) // neither, or both sides in one bar: unorderable, skip
                continue;
            if (!up && p.long_only)
                continue;
            r.signal = true;
            r.signal_utc = b.observed_utc;
            r.trigger_market_ts = b.market_ts;
            r.trigger_close = b.close;
            return r;
        }
        if (b.market_ts == s.open_ts + p.entry_offset * 60) {
            r.signal = true;
            r.signal_utc = b.observed_utc;
            r.trigger_market_ts = b.market_ts;
            r.trigger_close = b.close;
            return r;
        }
    }
    if (!r.range_ready)
        r.why = p.breakout ? "range bars never all arrived" : "no entry bar arrived";
    else
        r.why = "no breakout before the deadline";
    return r;
}

// The newest bar a process actually held at the flatten deadline, and how stale it was. This is
// the only price it could have shown at that instant; it is not an executable price.
inline View deadline_view(const std::vector<ObservedBar> &obs, std::int64_t deadline_ts) {
    return view_at(obs, deadline_ts);
}

// Bars the session calendar expects that were never observed at all.
inline std::vector<std::int64_t> missing_market_ts(const std::vector<ObservedBar> &obs,
                                                   std::int64_t open_ts, std::int64_t close_ts,
                                                   std::int64_t interval_s) {
    std::vector<std::int64_t> have;
    have.reserve(obs.size());
    for (const auto &b : obs)
        have.push_back(b.market_ts);
    std::sort(have.begin(), have.end());
    std::vector<std::int64_t> missing;
    for (std::int64_t t = open_ts; t < close_ts; t += interval_s)
        if (!std::binary_search(have.begin(), have.end(), t))
            missing.push_back(t);
    return missing;
}

// A session is finalized when every bar the calendar expects has arrived - not when a fixed
// clock offset says it should have. After a grace period an incomplete session is finalized as
// incomplete so it is recorded, and a later poll can repair it.
struct FinalizeDecision {
    bool finalize{false};
    bool complete{false};
    std::string why;
};

inline FinalizeDecision finalize_decision(std::int64_t expected, std::int64_t received,
                                          std::int64_t as_of, std::int64_t close_ts,
                                          std::int64_t grace_s) {
    FinalizeDecision d;
    if (expected > 0 && received >= expected) {
        d.finalize = true;
        d.complete = true;
        d.why = "all expected bars received";
    } else if (as_of >= close_ts + grace_s) {
        d.finalize = true;
        d.complete = false;
        d.why = "grace period elapsed with missing bars";
    } else {
        d.why = "waiting for expected bars";
    }
    return d;
}

// A roll decided at decision_ts takes effect at the next session open after it. Deciding during
// a session must never switch the contract inside that session.
inline std::int64_t roll_effective_ts(
    const std::vector<std::pair<std::int64_t, std::int64_t>> &sessions, std::int64_t decision_ts) {
    std::int64_t best = 0;
    for (const auto &s : sessions)
        if (s.first > decision_ts && (best == 0 || s.first < best))
            best = s.first;
    return best;
}

// Only a session recorded incomplete, whose bars have since all arrived, is rewritten.
// How many of the session's expected bar timestamps are present, exactly once, on the grid
// open + k*interval for k in [0, (close-open)/interval). A row count is not enough: one gap
// plus one duplicate, or one gap plus one off-grid bar, leaves the count right and the session
// wrong. Duplicates collapse; a timestamp that is not on the grid is never counted.
inline std::int64_t covered_bars(const std::vector<ObservedBar> &in, std::int64_t open,
                                 std::int64_t close, std::int64_t interval) {
    if (interval <= 0 || close <= open)
        return 0;
    std::vector<std::int64_t> ts;
    ts.reserve(in.size());
    for (const auto &b : in)
        ts.push_back(b.market_ts);
    std::sort(ts.begin(), ts.end());
    ts.erase(std::unique(ts.begin(), ts.end()), ts.end());
    std::int64_t covered = 0;
    std::size_t i = 0;
    for (std::int64_t t = open; t < close; t += interval) {
        while (i < ts.size() && ts[i] < t)
            ++i;
        if (i < ts.size() && ts[i] == t) {
            ++covered;
            ++i;
        }
    }
    return covered;
}

inline bool needs_repair(bool recorded_complete, bool now_complete) {
    return !recorded_complete && now_complete;
}

// The ledger schema, one header and one row per session:
//   session,arm,side,retro_entry_utc,retro_exit_utc,retro_net,execution,reason
// A no_trade row keeps all eight fields: the three price/P&L fields empty (not zero),
// execution unknown, a reason. Written only here so the shape cannot drift again - a missing
// comma once produced 7-field rows that shifted every column a by-name reader reads.
inline std::string no_trade_ledger_row(const std::string &session, const std::string &arm,
                                       const std::string &reason) {
    return session + "," + arm + ",no_trade,,,,unknown," + reason;
}

} // namespace algo::shadow
