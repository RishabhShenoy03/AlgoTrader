#pragma once
// Arm planning for the MNQ research test: pure functions over bars, no broker, no state.
//
// One rule matters more than the rest here: a one-minute entry bar cannot say whether the
// prices it contains printed before or after the fill. The policy is conservative and is
// applied in exactly one place (this file) so it can be tested: on the entry bar the STOP
// may trigger and the TARGET may not, and on later bars the adverse extreme is assumed
// first.
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace algo::arms {

struct Bar {
    std::int64_t ts{};
    double open{}, high{}, low{}, close{};
};

struct SessionInfo {
    std::string trade_date;  // YYYY-MM-DD
    std::int64_t open_ts{};  // 17:00 CT, epoch seconds
    std::int64_t close_ts{}; // exchange close, epoch seconds
    std::string label;       // "regular", "12:00 CT early close", ...
    int weekday{};           // 0 = Sunday .. 6 = Saturday, of the trade date
};

// What an entry bar is allowed to do. Bar data cannot order the high and the low inside the
// minute in which the entry fills, and a target printed there may predate the fill.
enum class EntryBarPolicy {
    StopOnly,   // default: the adverse side may trigger, the favourable side may not
    IgnoreBoth, // nothing can exit on the entry bar
    BothSides   // either may trigger, adverse first (optimistic for the stop, generous for target)
};

struct ArmParams {
    bool breakout{false};
    int entry_offset{990};    // minutes after the session open; 990 = 09:30 CT
    int range_start{930};     // 930 = 08:30 CT
    int range_minutes{60};
    double stop_points{50.0};
    double target_r{2.0};
    bool long_only{true};
    // 15:09 CT = 1329 minutes after the 17:00 CT open (420 + 909). The 15:10 rule is 1330;
    // exiting one minute inside it keeps the rules layer's own session flatten from acting.
    // (An earlier build used 1339 = 15:19 CT, which ran past the deadline and let the rules
    // layer close every left-open position at 15:10 instead.)
    std::int64_t deadline_offset{1329};
    EntryBarPolicy entry_policy{EntryBarPolicy::StopOnly};
};

struct Leg {
    bool traded{false};
    std::int64_t entry_ts{}, exit_ts{};
    double entry_ref{}, exit_ref{}, stop{}, target{};
    bool is_long{true};
    std::string exit_reason; // stop | target | flatten
    std::string skip;        // why no trade, when traded == false
};

// The firm's flatten deadline in this session: 15:10 CT, or one minute before an earlier
// exchange close. Early closes therefore move the deadline instead of being ignored.
inline std::int64_t deadline_ts(const SessionInfo &s, const ArmParams &p) {
    const std::int64_t firm = s.open_ts + p.deadline_offset * 60;
    const std::int64_t close = s.close_ts - 60;
    return std::min(firm, close);
}

inline Leg skipped(const std::string &why) {
    Leg l;
    l.skip = why;
    return l;
}

// bars must be sorted and belong to this session.
inline Leg plan(const std::vector<Bar> &bars, const SessionInfo &s, const ArmParams &p) {
    if (bars.empty())
        return skipped("no bars");
    const std::int64_t dl = deadline_ts(s, p);

    auto at = [&](std::int64_t ts) -> const Bar * {
        auto it = std::lower_bound(bars.begin(), bars.end(), ts,
                                   [](const Bar &b, std::int64_t t) { return b.ts < t; });
        return (it != bars.end() && it->ts == ts) ? &*it : nullptr;
    };
    auto first_at_or_after = [&](std::int64_t ts) {
        return std::lower_bound(bars.begin(), bars.end(), ts,
                                [](const Bar &b, std::int64_t t) { return b.ts < t; });
    };

    double entry_ref = 0.0, stop = 0.0, target = 0.0;
    std::int64_t entry_ts = 0;
    bool is_long = true;
    size_t entry_index = 0;

    if (p.breakout) {
        const std::int64_t r_start = s.open_ts + p.range_start * 60;
        const std::int64_t r_end = r_start + p.range_minutes * 60;
        double rh = -1e300, rl = 1e300;
        int n = 0;
        for (const auto &b : bars) {
            if (b.ts < r_start || b.ts >= r_end)
                continue;
            rh = std::max(rh, b.high);
            rl = std::min(rl, b.low);
            ++n;
        }
        if (n == 0)
            return skipped("no bars in the initial balance");
        if (!(rh > rl))
            return skipped("degenerate range");

        bool found = false;
        for (size_t i = 0; i < bars.size(); ++i) {
            const auto &b = bars[i];
            if (b.ts < r_end || b.ts > dl)
                continue;
            const bool up = b.high > rh, down = b.low < rl;
            if (up && down)
                return skipped("both sides of the range broken in one bar");
            if (!up && !down)
                continue;
            if (!up && p.long_only)
                continue;
            found = true;
            entry_index = i;
            entry_ts = b.ts;
            is_long = up;
            if (up) {
                entry_ref = std::max(rh, b.open);
                stop = rl;
                target = entry_ref + p.target_r * (entry_ref - stop);
            } else {
                entry_ref = std::min(rl, b.open);
                stop = rh;
                target = entry_ref - p.target_r * (stop - entry_ref);
            }
            break;
        }
        if (!found)
            return skipped("no breakout before the deadline");
    } else {
        entry_ts = s.open_ts + static_cast<std::int64_t>(p.entry_offset) * 60;
        const Bar *b = at(entry_ts);
        if (!b)
            return skipped("no bar at the entry instant");
        if (entry_ts > dl)
            return skipped("entry instant after the deadline");
        auto it = std::lower_bound(bars.begin(), bars.end(), entry_ts,
                                   [](const Bar &x, std::int64_t t) { return x.ts < t; });
        entry_index = static_cast<size_t>(std::distance(bars.begin(), it));
        entry_ref = b->open;
        stop = entry_ref - p.stop_points;
        target = entry_ref + p.stop_points * p.target_r;
    }

    Leg leg;
    leg.traded = true;
    leg.entry_ts = entry_ts;
    leg.entry_ref = entry_ref;
    leg.stop = stop;
    leg.target = target;
    leg.is_long = is_long;

    // Entry bar. Under StopOnly a target printed inside it is not credited, because the bar
    // cannot prove it printed after the fill; under IgnoreBoth no exit is possible; under
    // BothSides either may trigger, adverse first.
    const auto &eb = bars[entry_index];
    const bool stop_in_entry = is_long ? (eb.low <= stop) : (eb.high >= stop);
    const bool target_in_entry = is_long ? (eb.high >= target) : (eb.low <= target);
    auto entry_exit = [&](bool stop_side) {
        leg.exit_ts = eb.ts;
        if (stop_side)
            leg.exit_ref = is_long ? std::min(stop, eb.open) : std::max(stop, eb.open);
        else
            leg.exit_ref = is_long ? std::max(target, eb.open) : std::min(target, eb.open);
        leg.exit_reason = stop_side ? "stop" : "target";
        return leg;
    };
    if (p.entry_policy == EntryBarPolicy::BothSides) {
        if (stop_in_entry)
            return entry_exit(true);
        if (target_in_entry)
            return entry_exit(false);
    } else if (p.entry_policy == EntryBarPolicy::StopOnly && stop_in_entry) {
        return entry_exit(true);
    }

    for (size_t i = entry_index + 1; i < bars.size(); ++i) {
        const auto &b = bars[i];
        if (b.ts > dl)
            break;
        if (is_long) {
            if (b.low <= stop) {
                leg.exit_ts = b.ts;
                leg.exit_ref = std::min(stop, b.open);
                leg.exit_reason = "stop";
                return leg;
            }
            if (b.high >= target) {
                leg.exit_ts = b.ts;
                leg.exit_ref = std::max(target, b.open);
                leg.exit_reason = "target";
                return leg;
            }
        } else {
            if (b.high >= stop) {
                leg.exit_ts = b.ts;
                leg.exit_ref = std::max(stop, b.open);
                leg.exit_reason = "stop";
                return leg;
            }
            if (b.low <= target) {
                leg.exit_ts = b.ts;
                leg.exit_ref = std::min(target, b.open);
                leg.exit_reason = "target";
                return leg;
            }
        }
    }

    // No stop or target: flatten at the last mark at or before the deadline.
    const Bar *last = nullptr;
    for (const auto &b : bars)
        if (b.ts <= dl && b.ts >= entry_ts)
            last = &b;
    if (!last)
        return skipped("no bar to flatten on");
    leg.exit_ts = last->ts;
    leg.exit_ref = last->close;
    leg.exit_reason = "flatten";
    return leg;
}

} // namespace algo::arms
