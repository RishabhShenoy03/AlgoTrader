// Forward shadow runner: replays the frozen arms as if a live process were seeing the bars
// arrive, and writes the evidence a live run would leave behind. No broker, no orders, no
// network: everything here is hypothetical and labelled as such.
//
// Two things make it a shadow test rather than another backtest:
//   1. `--lag` is the measured feed delay. A signal is stamped with the instant it could be
//      KNOWN (bar end + lag), not the instant its bar started, and the price it could have
//      acted on is that bar's close - never a later bar's.
//   2. Each session is written once and never reprocessed. Re-running with the same or an
//      earlier `--as-of` adds nothing, which is what makes a restart safe.
#include "Arms.hpp"
#include "PropFirm.hpp"
#include "Shadow.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace algo;

namespace {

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
    if (std::sscanf(s.c_str(), "%d-%d-%d%c%d:%d:%d%c", &y, &m, &d, &t, &hh, &mm, &ss, &z) != 8)
        throw std::runtime_error("bad timestamp: " + s);
    return days_from_civil(y, static_cast<unsigned>(m), static_cast<unsigned>(d)) * 86400 + hh * 3600 +
           mm * 60 + ss;
}

std::string iso(std::int64_t ts) {
    std::time_t t = static_cast<std::time_t>(ts);
    std::tm tm{};
    gmtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

int weekday_of(const std::string &date) {
    const std::int64_t d = days_from_civil(std::stoi(date.substr(0, 4)), std::stoi(date.substr(5, 2)),
                                           std::stoi(date.substr(8, 2)));
    return static_cast<int>(((d % 7) + 4 + 7) % 7);
}

std::string args(int argc, char **argv, const std::string &name, const std::string &fallback = "") {
    for (int i = 1; i + 1 < argc; ++i)
        if (name == argv[i])
            return argv[i + 1];
    return fallback;
}

struct Row {
    std::string trade_date, open_utc, close_utc, label;
};

struct Costs {
    double commission{0.37}, fee{0.25}, tick_size{0.25};
    int slip_ticks{1};
};

std::string q(double v, int prec = 2) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", prec, v);
    return buf;
}

} // namespace

int main(int argc, char **argv) {
    try {
        const auto config_path = args(argc, argv, "--config");
        const auto schedule_path = args(argc, argv, "--schedule");
        const auto bars_path = args(argc, argv, "--bars");
        const auto arm = args(argc, argv, "--arm", "orb");
        const auto cost_name = args(argc, argv, "--cost", "base");
        const auto out_root = args(argc, argv, "--out", "results/shadow");
        const auto lag_s = std::stoll(args(argc, argv, "--lag", "600"));
        const auto as_of_s = args(argc, argv, "--as-of", "now");
        const int contracts = std::stoi(args(argc, argv, "--contracts", "1"));
        if (config_path.empty() || schedule_path.empty() || bars_path.empty()) {
            std::cerr << "usage: prop_shadow --config FILE --schedule CSV --bars CSV --arm "
                         "monday|orb|combined|control [--cost base|stressed] [--lag SECONDS] "
                         "[--as-of YYYY-MM-DDTHH:MM:SSZ|now] --out DIR\n";
            return 2;
        }
        const std::int64_t as_of = (as_of_s == "now") ? static_cast<std::int64_t>(std::time(nullptr))
                                                      : parse_utc(as_of_s);

        prop::Rules rules = prop::load_rules(config_path);
        Costs costs;
        if (cost_name == "stressed") {
            costs.commission = 0.90;
            costs.fee = 0.60;
            costs.slip_ticks = 3;
        } else if (cost_name != "base") {
            throw std::runtime_error("--cost must be base or stressed");
        }
        costs.tick_size = rules.tick_size;
        rules.commission_per_contract_side = costs.commission;
        rules.exchange_fee_per_contract_side = costs.fee;

        std::vector<Row> rows;
        {
            std::ifstream in(schedule_path);
            std::string line;
            std::getline(in, line);
            while (std::getline(in, line)) {
                if (line.empty())
                    continue;
                std::istringstream ss(line);
                Row r;
                std::getline(ss, r.trade_date, ',');
                std::getline(ss, r.open_utc, ',');
                std::getline(ss, r.close_utc, ',');
                std::getline(ss, r.label, ',');
                rows.push_back(r);
            }
        }

        std::vector<arms::Bar> bars;
        {
            std::ifstream in(bars_path);
            std::string line;
            std::getline(in, line);
            // Map by header name: the raw export carries a ticker and a volume column, so a
            // positional read puts `1` in open and the high in close.
            std::vector<std::string> head;
            {
                std::istringstream hs(line);
                std::string c;
                while (std::getline(hs, c, ',')) {
                    if (!c.empty() && c.back() == '\r')
                        c.pop_back();
                    head.push_back(c);
                }
            }
            auto col = [&](std::initializer_list<const char *> names) {
                for (std::size_t i = 0; i < head.size(); ++i)
                    for (const char *n : names)
                        if (head[i] == n)
                            return i;
                throw std::runtime_error("bars: missing column");
            };
            const auto i_ts = col({"date", "timestamp", "time"});
            const auto i_o = col({"open"}), i_h = col({"high"}), i_l = col({"low"}), i_c = col({"close"});
            while (std::getline(in, line)) {
                if (line.empty())
                    continue;
                std::istringstream ss(line);
                std::string f;
                std::vector<std::string> v;
                while (std::getline(ss, f, ',')) {
                    if (!f.empty() && f.back() == '\r')
                        f.pop_back();
                    v.push_back(f);
                }
                if (v.size() <= std::max({i_ts, i_o, i_h, i_l, i_c}))
                    continue;
                bars.push_back({parse_utc(v[i_ts]), std::stod(v[i_o]), std::stod(v[i_h]),
                                std::stod(v[i_l]), std::stod(v[i_c])});
            }
        }
        if (bars.empty())
            throw std::runtime_error("no bars");
        std::sort(bars.begin(), bars.end(), [](const auto &a, const auto &b) { return a.ts < b.ts; });
        const std::int64_t interval = shadow::infer_interval_s(bars);

        arms::ArmParams monday_p;
        monday_p.breakout = false;
        monday_p.entry_offset = 990;
        monday_p.stop_points = 50;
        monday_p.target_r = 2;
        arms::ArmParams orb_p;
        orb_p.breakout = true;
        orb_p.range_start = 930;
        orb_p.range_minutes = 60;
        orb_p.long_only = false;
        orb_p.target_r = 2;

        const auto dir = std::filesystem::path(out_root) / arm;
        std::filesystem::create_directories(dir / "sessions");

        // Duplicate prevention: a session that already has an outcome is finished, whatever
        // happened to the process afterwards.
        auto done = [&](const std::string &date) {
            return std::filesystem::exists(dir / "sessions" / date / "outcome.json");
        };

        prop::Simulator sim(rules, bars.front().ts);
        const double multiplier = rules.tick_value / rules.tick_size;
        const double slip_pts = costs.slip_ticks * costs.tick_size;
        const double fees = 2.0 * (costs.commission + costs.fee) * contracts;

        const bool ledger_header = !std::filesystem::exists(dir / "ledger.csv");
        std::ofstream ledger(dir / "ledger.csv", std::ios::app);
        if (ledger_header)
            ledger << "session,arm,side,entry_utc,exit_utc,net,reason\n";

        int processed = 0, already = 0, not_yet = 0, skipped = 0;
        std::vector<arms::Bar> own;

        for (const auto &r : rows) {
            arms::SessionInfo s;
            s.trade_date = r.trade_date;
            s.open_ts = parse_utc(r.open_utc);
            s.close_ts = parse_utc(r.close_utc);
            s.label = r.label;
            s.weekday = weekday_of(r.trade_date);

            // A session is only eligible once its final bar could have been received.
            if (s.close_ts + interval + lag_s > as_of) {
                ++not_yet;
                continue;
            }
            // A finished session is REPLAYED, not skipped: the rules layer's balance is built
            // from the fills, so dropping a session on restart would silently reset the account
            // to its starting balance. Files are written once; the state is always rebuilt.
            const bool replay = done(r.trade_date);
            if (replay)
                ++already;

            own.clear();
            for (const auto &b : bars)
                if (b.ts >= s.open_ts && b.ts <= s.close_ts)
                    own.push_back(b);

            const std::int64_t expected = (s.close_ts - s.open_ts) / interval;
            const std::int64_t received = static_cast<std::int64_t>(own.size());

            arms::ArmParams p;
            if (arm == "monday" && s.weekday != 1) {
                // The Monday arm only trades Mondays. Without this gate it traded every session,
                // which is a different strategy, not a timing detail.
                if (!replay) {
                    const auto sdir0 = dir / "sessions" / r.trade_date;
                    std::filesystem::create_directories(sdir0);
                    std::ofstream f(sdir0 / "outcome.json");
                    f << "{\n  \"session\": \"" << r.trade_date << "\",\n  \"arm\": \"" << arm
                      << "\",\n  \"traded\": false,\n  \"skip\": \"not a Monday\",\n"
                      << "  \"bars_expected\": " << expected << ",\n  \"bars_received\": " << received
                      << ",\n  \"data_complete\": " << (expected == received ? "true" : "false")
                      << ",\n  \"hypothetical\": true\n}\n";
                    ledger << r.trade_date << ',' << arm << ",no_trade,,,not a Monday\n";
                    ++skipped;
                }
                continue;
            }
            if (arm == "monday")
                p = monday_p;
            else if (arm == "control")
                p = monday_p;
            else if (arm == "orb")
                p = orb_p;
            else if (arm == "combined")
                p = (s.weekday == 1) ? monday_p : orb_p;
            else
                throw std::runtime_error("unknown arm " + arm);

            const auto leg = arms::plan(own, s, p);
            const auto sig = shadow::evaluate(own, leg, interval, lag_s);
            const std::int64_t dl = arms::deadline_ts(s, p);

            const auto sdir = dir / "sessions" / r.trade_date;
            std::filesystem::create_directories(sdir);

            // Every bar's market time, the instant its close existed, the instant a process with
            // the measured delay received it, and its source. One row per bar, so a late or
            // missing bar is visible afterwards rather than inferred.
            if (!replay) {
                std::ofstream f(sdir / "bars_meta.csv");
                f << "market_ts,bar_end_utc,receipt_utc,source,gap_from_previous_s\n";
                std::int64_t prev = 0;
                for (const auto &b : own) {
                    const std::int64_t gap = prev ? b.ts - prev : 0;
                    f << iso(b.ts) << ',' << iso(b.ts + interval) << ',' << iso(b.ts + interval + lag_s)
                      << ",delayed_historical," << gap << '\n';
                    prev = b.ts;
                }
            }

            // Signals: only what the process could have written at the time.
            if (!replay) {
                std::ofstream f(sdir / "signals.csv");
                f << "session,arm,signal,hypothetical,trigger_bar_utc,bar_end_utc,decision_utc,"
                     "decision_price,feed_lag_s,detail\n";
                if (sig.ok)
                    f << r.trade_date << ',' << arm << ','
                      << (leg.is_long ? "long" : "short") << ",yes," << iso(sig.trigger_ts) << ','
                      << iso(sig.bar_end_ts) << ',' << iso(sig.decision_ts) << ','
                      << q(sig.decision_price) << ',' << lag_s << ",breakout_bar_close\n";
                else
                    f << r.trade_date << ',' << arm << ",none,yes,,,," << lag_s << ',' << sig.why << "\n";
            }

            std::string ledger_line = r.trade_date + "," + arm + ",";
            if (!sig.ok) {
                if (replay)
                    continue;
                ++skipped;
                {
                    std::ofstream f(sdir / "outcome.json");
                    f << "{\n  \"session\": \"" << r.trade_date << "\",\n  \"arm\": \"" << arm
                      << "\",\n  \"traded\": false,\n  \"skip\": \"" << sig.why
                      << "\",\n  \"bars_expected\": " << expected << ",\n  \"bars_received\": " << received
                      << ",\n  \"data_complete\": " << (expected == received ? "true" : "false")
                      << ",\n  \"hypothetical\": true\n}\n";
                }
                ledger_line += "no_trade,,," + std::string(sig.why);
                ledger << ledger_line << '\n';
                continue;
            }

            // ---- hypothetical order and fill ---------------------------------------------
            const double dir_sign = leg.is_long ? 1.0 : -1.0;
            const double entry_level = leg.entry_ref;
            const double entry_fill = entry_level + dir_sign * slip_pts;
            const double exit_fill = leg.exit_ref - dir_sign * slip_pts;
            const double gross = (leg.exit_ref - entry_level) * dir_sign * multiplier * contracts;
            const double net = gross - slip_pts * 2.0 * multiplier * contracts - fees;

            // What the delayed feed actually allowed: the trigger bar's close.
            const double delay_slip = shadow::adverse_side(sig.decision_price, entry_level, leg.is_long);
            const double risk = std::abs(entry_level - leg.stop);
            const bool level_gone = delay_slip > 0.0 && delay_slip >= risk;

            if (!replay) {
                std::ofstream f(sdir / "orders.csv");
                f << "session,arm,hypothetical,side,contracts,entry_level,stop,target,deadline_utc\n";
                f << r.trade_date << ',' << arm << ",yes," << (leg.is_long ? "buy" : "sell") << ','
                  << contracts << ',' << q(entry_level) << ',' << q(leg.stop) << ',' << q(leg.target)
                  << ',' << iso(dl) << '\n';
            }
            if (!replay) {
                std::ofstream f(sdir / "fills.csv");
                f << "session,model,hypothetical,side,qty,entry_utc,entry_px,exit_utc,exit_px,reason,"
                     "gross,slip,fees,net,note\n";
                f << r.trade_date << ",level_assumption,yes," << (leg.is_long ? "buy" : "sell") << ','
                  << contracts << ',' << iso(leg.entry_ts) << ',' << q(entry_fill) << ','
                  << iso(leg.exit_ts) << ',' << q(exit_fill) << ',' << leg.exit_reason << ','
                  << q(gross) << ',' << q(slip_pts * 2 * multiplier * contracts) << ',' << q(fees) << ','
                  << q(net) << ",frozen rule assumes the fill at the level\n";
                const double net_decision =
                    (leg.exit_ref - sig.decision_price) * dir_sign * multiplier * contracts -
                    slip_pts * 2.0 * multiplier * contracts - fees;
                f << r.trade_date << ",delayed_feed,yes," << (leg.is_long ? "buy" : "sell") << ','
                  << contracts << ',' << iso(sig.decision_ts) << ',' << q(sig.decision_price) << ','
                  << iso(leg.exit_ts) << ',' << q(exit_fill) << ',' << leg.exit_reason << ','
                  << q((leg.exit_ref - sig.decision_price) * dir_sign * multiplier * contracts) << ','
                  << q(slip_pts * 2 * multiplier * contracts) << ',' << q(fees) << ','
                  << (level_gone ? "nan" : q(net_decision)) << ','
                  << (level_gone ? "missed: the level was already through the stop by the time the bar arrived"
                                 : "entered at the first price the delayed feed allowed")
                  << '\n';
            }

            // ---- rules layer (the frozen evaluation) --------------------------------------
            const double balance_at_entry = sim.status().balance;
            double session_low_equity = balance_at_entry;
            if (!replay) {
                std::ofstream f(sdir / "marks.csv");
                f << "utc,close,equity\n";
                for (const auto &b : own) {
                    if (b.ts < leg.entry_ts || b.ts > leg.exit_ts)
                        continue;
                    const double adverse = leg.is_long ? b.low : b.high;
                    const double low_eq = balance_at_entry + (adverse - entry_fill) * dir_sign * multiplier * contracts;
                    session_low_equity = std::min(session_low_equity, low_eq);
                    f << iso(b.ts) << ',' << q(b.close) << ',' << q(low_eq) << '\n';
                }
            }

            for (const auto &b : own) {
                if (b.ts >= leg.entry_ts)
                    break;
                sim.mark(b.ts, b.close);
            }
            sim.fill(leg.entry_ts, leg.is_long, contracts, entry_fill);
            for (const auto &b : own)
                if (b.ts == leg.entry_ts) {
                    sim.extremes(b.ts, b.high, b.low);
                    break;
                }
            for (const auto &b : own) {
                if (b.ts <= leg.entry_ts)
                    continue;
                sim.extremes(b.ts, b.high, b.low);
                if (b.ts >= leg.exit_ts)
                    break;
            }
            if (sim.status().position != 0)
                sim.fill(leg.exit_ts, !leg.is_long, contracts, exit_fill);
            sim.finish(dl);
            const auto st = sim.status();

            if (!replay) {
                std::ofstream f(sdir / "outcome.json");
                f << "{\n"
                  << "  \"session\": \"" << r.trade_date << "\",\n"
                  << "  \"arm\": \"" << arm << "\",\n"
                  << "  \"hypothetical\": true,\n"
                  << "  \"traded\": true,\n"
                  << "  \"side\": \"" << (leg.is_long ? "long" : "short") << "\",\n"
                  << "  \"entry_utc\": \"" << iso(leg.entry_ts) << "\",\n"
                  << "  \"exit_utc\": \"" << iso(leg.exit_ts) << "\",\n"
                  << "  \"reason\": \"" << leg.exit_reason << "\",\n"
                  << "  \"net\": " << q(net) << ",\n"
                  << "  \"balance\": " << q(st.balance) << ",\n"
                  << "  \"threshold\": " << q(st.mll) << ",\n"
                  << "  \"session_low_equity\": " << q(session_low_equity) << ",\n"
                  << "  \"verdict\": \"" << st.verdict << "\",\n"
                  << "  \"bars_expected\": " << expected << ",\n"
                  << "  \"bars_received\": " << received << ",\n"
                  << "  \"data_complete\": " << (expected == received ? "true" : "false") << ",\n"
                  << "  \"signal_decision_utc\": \"" << iso(sig.decision_ts) << "\",\n"
                  << "  \"decision_slip_points\": " << q(delay_slip) << ",\n"
                  << "  \"missed_on_delayed_feed\": " << (level_gone ? "true" : "false") << "\n"
                  << "}\n";
            }

            if (!replay) {
                ledger_line += (leg.is_long ? "long" : "short") + std::string(",") + iso(leg.entry_ts) +
                               "," + iso(leg.exit_ts) + "," + q(net) + "," + leg.exit_reason;
                ledger << ledger_line << '\n';
                ++processed;
            }

            // Stop as soon as the firm's verdict is reached: the remaining sessions are not
            // part of this evaluation.
            if ((st.passed || st.failed) && !replay) {
                std::ofstream f(dir / "verdict.json");
                f << "{\n  \"arm\": \"" << arm << "\",\n  \"session\": \"" << r.trade_date << "\",\n"
                  << "  \"utc\": \"" << iso(dl) << "\",\n  \"verdict\": \"" << st.verdict << "\",\n"
                  << "  \"balance\": " << q(st.balance) << ",\n  \"threshold\": " << q(st.mll)
                  << ",\n  \"hypothetical\": true\n}\n";
            }
            if (st.passed || st.failed)
                break;
        }
        ledger.flush();

        const auto st = sim.status();
        {
            std::ofstream f(dir / "state.json");
            f << "{\n  \"arm\": \"" << arm << "\",\n  \"as_of\": \"" << iso(as_of) << "\",\n"
              << "  \"feed_lag_s\": " << lag_s << ",\n  \"bar_interval_s\": " << interval << ",\n"
              << "  \"bars_sha256_pending\": false,\n  \"sessions_processed\": " << processed
              << ",\n  \"sessions_already_done\": " << already << ",\n  \"sessions_not_yet_due\": "
              << not_yet << ",\n  \"sessions_skipped\": " << skipped << ",\n  \"balance\": "
              << q(st.balance) << ",\n  \"threshold\": " << q(st.mll) << ",\n  \"verdict\": \""
              << st.verdict << "\"\n}\n";
        }
        std::cout << "arm=" << arm << " processed=" << processed << " already=" << already
                  << " not_yet=" << not_yet << " skipped=" << skipped << " balance=" << q(st.balance)
                  << " threshold=" << q(st.mll) << " verdict=" << st.verdict << '\n';
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
}
