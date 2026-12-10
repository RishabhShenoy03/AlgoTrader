// Data-independent prop-firm evaluation runner: reads a rules file and OHLC bars, runs a
// 60-minute opening-range breakout with a documented conservative intrabar rule, and writes
// an event log. It never talks to a broker and cannot place an order.
#include "PropFirm.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace algo::prop;

namespace {

struct Bar {
    std::int64_t ts{};
    std::string stamp;
    double open{}, high{}, low{}, close{};
};

std::int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097LL + static_cast<long long>(doe) - 719468;
}

std::int64_t parse_utc(const std::string &s) {
    int y, m, d, hh, mm, ss;
    char t, z;
    if (std::sscanf(s.c_str(), "%d-%d-%d%c%d:%d:%d%c", &y, &m, &d, &t, &hh, &mm, &ss, &z) != 8 ||
        (t != 'T' && t != ' '))
        throw std::runtime_error("bad timestamp (want YYYY-MM-DDTHH:MM:SSZ): " + s);
    return days_from_civil(y, static_cast<unsigned>(m), static_cast<unsigned>(d)) * 86400 + hh * 3600 +
           mm * 60 + ss;
}

std::vector<Bar> load_bars(const std::string &path) {
    std::ifstream in(path);
    if (!in)
        throw std::runtime_error("cannot read bars: " + path);
    std::string line;
    std::getline(in, line);
    std::vector<Bar> bars;
    while (std::getline(in, line)) {
        if (line.empty())
            continue;
        std::istringstream row(line);
        std::string f[5];
        for (auto &x : f)
            std::getline(row, x, ',');
        Bar b;
        b.stamp = f[0];
        b.ts = parse_utc(f[0]);
        b.open = std::stod(f[1]);
        b.high = std::stod(f[2]);
        b.low = std::stod(f[3]);
        b.close = std::stod(f[4]);
        if (!(b.high >= std::max(b.open, b.close) && b.low <= std::min(b.open, b.close)))
            throw std::runtime_error("bar violates high/low bounds at " + b.stamp);
        bars.push_back(b);
    }
    if (bars.empty())
        throw std::runtime_error("no bars in " + path);
    std::sort(bars.begin(), bars.end(), [](const Bar &a, const Bar &b) { return a.ts < b.ts; });
    return bars;
}

std::string arg(int argc, char **argv, const std::string &name, const std::string &fallback) {
    for (int i = 1; i + 1 < argc; ++i)
        if (name == argv[i])
            return argv[i + 1];
    return fallback;
}

int local_minute(std::int64_t ts, const Rules &r) {
    const std::int64_t local = ts + static_cast<std::int64_t>(r.session_utc_offset_minutes) * 60;
    std::int64_t m = (local / 60) % 1440;
    if (m < 0)
        m += 1440;
    return static_cast<int>(m);
}

std::int64_t session_key(std::int64_t ts, const Rules &r) {
    const std::int64_t local = ts + static_cast<std::int64_t>(r.session_utc_offset_minutes) * 60;
    const std::int64_t shifted = local - static_cast<std::int64_t>(r.session_open_minute) * 60;
    std::int64_t d = shifted / 86400;
    if (shifted < 0 && shifted % 86400 != 0)
        --d;
    return d;
}

struct Summary {
    int sessions{};
    int long_entries{};
    int short_entries{};
    int skipped_ambiguous{};
    int skipped_after_cutoff{};
    int skipped_after_verdict{};
    int rejected_entries{};
    int stop_exits{};
    int target_exits{};
    int close_exits{};
};

} // namespace

int main(int argc, char **argv) {
    try {
        const auto config = arg(argc, argv, "--config", "");
        const auto bars_path = arg(argc, argv, "--bars", "");
        if (config.empty() || bars_path.empty()) {
            std::cerr << "usage: prop_sim --config FILE --bars OHLC.csv [--out DIR] "
                         "[--range-minutes 60] [--range-start-minutes 0] [--target-r 2] [--contracts 1]\n"
                         "bars CSV: timestamp,open,high,low,close (UTC ISO timestamps)\n";
            return 2;
        }
        Rules rules = load_rules(config);
        if (arg(argc, argv, "--ignore-verdict", "no") == "yes")
            rules.stop_at_verdict = false;
        const int range_minutes = std::stoi(arg(argc, argv, "--range-minutes", "60"));
        // Where the initial balance starts, in minutes after the session open (17:00 CT).
        // 0 = the futures session open; 930 = 09:30 ET cash open (08:30 CT).
        const int range_start = std::stoi(arg(argc, argv, "--range-start-minutes", "0"));
        const double target_r = std::stod(arg(argc, argv, "--target-r", "2"));
        const int contracts = std::stoi(arg(argc, argv, "--contracts", "1"));
        const auto out = arg(argc, argv, "--out", "results/prop-sim");
        const auto bars = load_bars(bars_path);

        const auto stamp = [&] {
            const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
            std::tm tm{};
            gmtime_r(&now, &tm);
            char buf[32];
            std::strftime(buf, sizeof buf, "%Y-%m-%dT%H-%M-%SZ", &tm);
            return std::string(buf);
        }();
        const auto dir = std::filesystem::path(out) / stamp;
        std::filesystem::create_directories(dir);

        Simulator sim(rules, bars.front().ts);
        Summary summary;

        std::optional<std::int64_t> session;
        bool range_open = false;
        bool traded_this_session = false;
        double range_high = -1e300, range_low = 1e300;
        std::int64_t range_end_ts = 0;
        struct Position {
            bool active{};
            bool is_long{};
            double entry{}, stop{}, target{};
            std::int64_t entry_ts{};
        } pos;

        for (const auto &b : bars) {
            const auto key = session_key(b.ts, rules);
            const int minute = local_minute(b.ts, rules);
            if (!session || key != *session) {
                session = key;
                ++summary.sessions;
                range_open = true;
                range_high = -1e300;
                range_low = 1e300;
                range_end_ts = b.ts; // computed from the first bar's window below
                pos = {};
                traded_this_session = false;
            }
            const int minutes_into = [&] {
                int m = minute - rules.session_open_minute;
                if (m < 0)
                    m += 1440;
                return m;
            }();
            if (range_open && minutes_into >= range_start && minutes_into < range_start + range_minutes) {
                range_high = std::max(range_high, b.high);
                range_low = std::min(range_low, b.low);
                sim.mark(b.ts, b.close);
                continue;
            }
            if (range_open && minutes_into >= range_start + range_minutes) {
                range_open = false;
                (void)range_end_ts;
            }

            if (!pos.active && !traded_this_session && range_low < range_high) {
                const bool broke_up = b.high > range_high;
                const bool broke_down = b.low < range_low;
                if (broke_up && broke_down) {
                    // Bar data cannot order the two breaks; skip rather than pick one.
                    ++summary.skipped_ambiguous;
                    traded_this_session = true;
                    sim.mark(b.ts, b.close);
                    continue;
                }
                if (broke_up || broke_down) {
                    // One attempt per session, whether or not it is taken: otherwise every
                    // later bar that is still outside the range fires another "entry".
                    traded_this_session = true;
                    const double slip = rules.slippage_ticks * rules.tick_size;
                    pos.active = true;
                    pos.is_long = broke_up;
                    if (broke_up) {
                        // Gap through the level fills at the open, not at the level.
                        pos.entry = std::max(range_high, b.open) + slip;
                    pos.entry_ts = b.ts;
                        pos.stop = range_low;
                        pos.target = pos.entry + target_r * (pos.entry - pos.stop);
                    } else {
                        pos.entry = std::min(range_low, b.open) - slip;
                        pos.entry_ts = b.ts;
                        pos.stop = range_high;
                        pos.target = pos.entry - target_r * (pos.stop - pos.entry);
                    }
                    if (!sim.can_trade(b.ts)) {
                        pos = {};
                        if (sim.status().passed || sim.status().failed)
                            ++summary.skipped_after_verdict;   // evaluation already decided
                        else
                            ++summary.skipped_after_cutoff;    // past the firm's entry cutoff
                        sim.mark(b.ts, b.close);
                        continue;
                    }
                    sim.fill(b.ts, pos.is_long, contracts, pos.entry);
                    if (sim.status().position == 0) {
                        // The rules layer refused the fill; do not pretend to hold it.
                        pos = {};
                        ++summary.rejected_entries;
                    } else if (pos.is_long) {
                        ++summary.long_entries;
                    } else {
                        ++summary.short_entries;
                    }
                }
            }

            if (pos.active) {
                const double slip = rules.slippage_ticks * rules.tick_size;
                // Conservative intrabar rule: assume the adverse extreme printed first, and
                // a stop that gaps fills at the open, worse than its trigger.
                if (pos.is_long) {
                    if (b.low <= pos.stop) {
                        sim.fill(b.ts, false, contracts, std::min(pos.stop, b.open) - slip);
                        pos = {};
                        ++summary.stop_exits;
                    } else if (b.ts != pos.entry_ts && b.high >= pos.target) {
                        sim.fill(b.ts, false, contracts, std::max(pos.target, b.open));
                        pos = {};
                        ++summary.target_exits;
                    }
                } else {
                    if (b.high >= pos.stop) {
                        sim.fill(b.ts, true, contracts, std::max(pos.stop, b.open) + slip);
                        pos = {};
                        ++summary.stop_exits;
                    } else if (b.ts != pos.entry_ts && b.low <= pos.target) {
                        sim.fill(b.ts, true, contracts, std::min(pos.target, b.open));
                        pos = {};
                        ++summary.target_exits;
                    }
                }
            }
            sim.mark(b.ts, b.close);
            sim.extremes(b.ts, b.high, b.low);
        }
        sim.finish(bars.back().ts);
        for (const auto &e : sim.events())
            if (e.kind == "flatten")
                ++summary.close_exits;

        const auto st = sim.status();
        {
            std::ofstream events(dir / "events.csv");
            events << "timestamp,kind,detail,equity\n";
            for (const auto &e : sim.events())
                events << e.ts << ',' << e.kind << ",\"" << e.detail << "\"," << e.equity << '\n';
        }
        {
            std::ofstream s(dir / "summary.md");
            s << "# Prop-firm evaluation (simulated)\n\n";
            s << "- Rules: " << rules.name << " v" << rules.version << "\n";
            s << "- Source: " << rules.source << "\n";
            s << "- Bars: " << bars_path << " (" << bars.size() << " bars, " << summary.sessions
              << " sessions)\n";
            s << "- Strategy: " << range_minutes << "-minute initial balance from +" << range_start
              << " min after the session open (" << (range_start == 0 ? "17:00 CT" : "declared anchor")
              << "), breakout entry, " << target_r << "R target, " << contracts << " contract(s)\n\n";
            s << "| Metric | Value |\n| --- | ---: |\n";
            s << "| Verdict | " << st.verdict << " |\n";
            s << "| Balance | " << st.balance << " |\n";
            s << "| Realised | " << st.realised << " |\n";
            s << "| Max loss threshold | " << st.mll << " |\n";
            s << "| Trading days | " << st.trading_days << " |\n";
            s << "| Best day | " << st.best_day << " |\n";
            s << "| Entries long/short | " << summary.long_entries << " / " << summary.short_entries
              << " |\n";
            s << "| Exits stop/target/close | " << summary.stop_exits << " / " << summary.target_exits
              << " / " << summary.close_exits << " |\n";
            s << "| Skipped (both sides broke in one bar) | " << summary.skipped_ambiguous << " |\n";
            s << "| Skipped (breakout after the entry cutoff) | " << summary.skipped_after_cutoff << " |\n";
            s << "| Skipped (evaluation already decided) | " << summary.skipped_after_verdict << " |\n";
            s << "| Entries refused by the rules layer | " << summary.rejected_entries << " |\n\n";
            s << "Bar data cannot order intrabar extremes: an open position is judged on its adverse\n";
            s << "extreme first, and a stop that gaps fills at the bar open, worse than the trigger.\n";
            s << "This is a simulation of published rules, not the firm's platform, and not a payout.\n";
        }
        std::cout << "prop_sim: " << st.verdict << " | balance=" << st.balance << " | mll=" << st.mll
                  << " | trades=" << (summary.long_entries + summary.short_entries) << " | out="
                  << dir << '\n';
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "prop_sim: " << e.what() << '\n';
        return 2;
    }
}
