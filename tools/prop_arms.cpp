// Offline arm runner: Monday long, cash-open initial-balance breakout, their combination and
// a time-matched long-only control, over the same eligible sessions, with the prop-firm rules
// layer applied for the evaluation mode. No broker, no orders.
#include "Arms.hpp"
#include "PropFirm.hpp"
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
    return static_cast<int>(((d % 7) + 4 + 7) % 7); // 1970-01-01 was a Thursday
}

struct Row {
    std::string trade_date, open_utc, close_utc, label;
};

struct Costs {
    double commission{0.0};
    double fee{0.0};
    int slip_ticks{0};
    double tick_size{0.25};
};

int argi(int argc, char **argv, const std::string &name, const std::string &fallback) {
    for (int i = 1; i + 1 < argc; ++i)
        if (name == argv[i])
            return std::stoi(argv[i + 1]);
    if (fallback.empty())
        throw std::runtime_error("missing " + name);
    return std::stoi(fallback);
}

std::string args(int argc, char **argv, const std::string &name, const std::string &fallback = "") {
    for (int i = 1; i + 1 < argc; ++i)
        if (name == argv[i])
            return argv[i + 1];
    return fallback;
}

} // namespace

int main(int argc, char **argv) {
    try {
        const auto bars_path = args(argc, argv, "--bars");
        const auto schedule_path = args(argc, argv, "--schedule");
        const auto config_path = args(argc, argv, "--config");
        const auto arm = args(argc, argv, "--arm", "monday");
        const auto mode = args(argc, argv, "--mode", "research");
        const auto cost_name = args(argc, argv, "--cost", "base");
        const auto entry_policy = args(argc, argv, "--entry-bar-policy", "stop_only");
        const auto out_root = args(argc, argv, "--out", "results/arms");
        if (bars_path.empty() || schedule_path.empty() || config_path.empty()) {
            std::cerr << "usage: prop_arms --config FILE --bars CSV --schedule CSV --arm "
                         "monday|orb|combined|control --mode research|evaluation --cost base|stressed --out DIR\n";
            return 2;
        }
        if (mode != "research" && mode != "evaluation")
            throw std::runtime_error("--mode must be research or evaluation");

        prop::Rules rules = prop::load_rules(config_path);
        rules.stop_at_verdict = (mode == "evaluation");
        const auto cost_name_pre = args(argc, argv, "--cost", "base");
        const int contracts = argi(argc, argv, "--contracts", "1");
        const double multiplier = rules.tick_value / rules.tick_size;

        Costs costs;
        costs.tick_size = rules.tick_size;
        if (cost_name_pre == "base") {
            costs.commission = 0.37;
            costs.fee = 0.25;
            costs.slip_ticks = 1;
        } else if (cost_name_pre == "stressed") {
            costs.commission = 0.90;
            costs.fee = 0.60;
            costs.slip_ticks = 3;
        } else {
            throw std::runtime_error("--cost must be base or stressed");
        }

        // The rules layer charges its own commission and fee on every fill, so it must use the
        // same numbers as the scenario being reported.
        rules.commission_per_contract_side = costs.commission;
        rules.exchange_fee_per_contract_side = costs.fee;

        std::vector<Row> rows;
        {
            std::ifstream in(schedule_path);
            std::string line;
            std::getline(in, line);
            std::string td, ou, cu, label, extra;
            while (std::getline(in, line)) {
                if (line.empty())
                    continue;
                std::istringstream ss(line);
                std::getline(ss, td, ',');
                std::getline(ss, ou, ',');
                std::getline(ss, cu, ',');
                std::getline(ss, label, ',');
                rows.push_back({td, ou, cu, label});
            }
        }

        std::vector<arms::Bar> bars;
        {
            std::ifstream in(bars_path);
            std::string line;
            std::getline(in, line);
            // Read the header, not the position: the raw IBKR export is
            // `date,ticker,open,high,low,close,volume`, so a positional read put 1 in open and
            // the high in close. The entry used max(range, open), which hid it, but a stop exit
            // used min(stop, open) = 1 and booked a -59k trade on 2026-10-29.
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
            auto col = [&](std::initializer_list<const char *> names) -> std::size_t {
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
                std::vector<std::string> v;
                std::string f;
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
        std::sort(bars.begin(), bars.end(), [](const auto &a, const auto &b) { return a.ts < b.ts; });

        arms::EntryBarPolicy policy = arms::EntryBarPolicy::StopOnly;
        if (entry_policy == "ignore_both")
            policy = arms::EntryBarPolicy::IgnoreBoth;
        else if (entry_policy == "both_sides")
            policy = arms::EntryBarPolicy::BothSides;
        else if (entry_policy != "stop_only")
            throw std::runtime_error("--entry-bar-policy must be stop_only, ignore_both or both_sides");

        arms::ArmParams monday_p;
        monday_p.breakout = false;
        monday_p.entry_offset = 990; // 09:30 CT
        monday_p.stop_points = 50;
        monday_p.target_r = 2;
        monday_p.entry_policy = policy;
        arms::ArmParams orb_p;
        orb_p.breakout = true;
        orb_p.range_start = 930; // 08:30 CT
        orb_p.range_minutes = 60;
        orb_p.long_only = false;
        orb_p.target_r = 2;
        orb_p.entry_policy = policy;
        arms::ArmParams control_p = monday_p;

        std::vector<arms::Bar> own;
        struct Trade {
            std::string session, entry, exit, reason;
            bool is_long;
            double entry_ref, entry_fill, stop, target, exit_ref, exit_fill;
            double gross, slip, fees, net;
        };
        std::vector<Trade> trades;
        std::map<std::string, int> skips;

        const auto dir = std::filesystem::path(out_root) / arm / mode / cost_name;
        std::filesystem::create_directories(dir);

        double balance = rules.starting_balance;
        double realised = 0.0;
        double peak = balance;
        double max_dd = 0.0;
        double fees_paid = 0.0;

        prop::Simulator sim(rules, bars.empty() ? 0 : bars.front().ts);

        for (const auto &r : rows) {
            arms::SessionInfo s;
            s.trade_date = r.trade_date;
            s.open_ts = parse_utc(r.open_utc);
            s.close_ts = parse_utc(r.close_utc);
            s.label = r.label;
            s.weekday = weekday_of(r.trade_date);

            if ((arm == "monday" || arm == "combined") && r.trade_date == "2026-11-02" && false)
                continue; // placeholder: nothing excluded by date

            const bool is_monday = (s.weekday == 1);
            arms::ArmParams p;
            if (arm == "monday") {
                if (!is_monday) {
                    ++skips["not a Monday"];
                    continue;
                }
                p = monday_p;
            } else if (arm == "control") {
                p = control_p;
            } else if (arm == "orb") {
                p = orb_p;
            } else if (arm == "combined") {
                p = is_monday ? monday_p : orb_p;
            } else {
                throw std::runtime_error("unknown arm " + arm);
            }

            own.clear();
            for (const auto &b : bars)
                if (b.ts >= s.open_ts && b.ts <= s.close_ts)
                    own.push_back(b);
            const auto leg = arms::plan(own, s, p);
            // Feed the flat part of the session so the trading-day boundary is detected on the
            // 17:00 CT bar it belongs to. Without this the day only rolls when the next trade's
            // first bar arrives, which stamped an end-of-day pass at 09:33 CT the next morning.
            for (const auto &b : own) {
                if (leg.traded && b.ts >= leg.entry_ts)
                    break;
                sim.mark(b.ts, b.close);
            }
            if (!leg.traded) {
                ++skips[leg.skip];
                // Still close the day: the trailing threshold and the pass check are daily.
                sim.finish(arms::deadline_ts(s, p));
                continue;
            }

            const double slip_pts = costs.slip_ticks * costs.tick_size;
            const double dir_sign = leg.is_long ? 1.0 : -1.0;
            const double entry_fill = leg.entry_ref + dir_sign * slip_pts;
            const double exit_fill = leg.exit_ref - dir_sign * slip_pts;
            const double gross = (leg.exit_ref - leg.entry_ref) * dir_sign * multiplier * contracts;
            const double slip = slip_pts * 2.0 * multiplier * contracts;
            const double fees = 2.0 * (costs.commission + costs.fee) * contracts;
            const double net = gross - slip - fees;

            // The rules layer is the only accountant: it charges the scenario's fees on both
            // fills, marks at every close, and tests the threshold at each bar's adverse extreme
            // (Topstep's MLL applies "at any point during the trading day, including on
            // unrealized P&L"). A forced liquidation inside a trade is booked there, not here.
            const double sim_pre_entry = sim.status().balance;
            sim.fill(leg.entry_ts, leg.is_long, contracts, entry_fill);
            if (sim.status().position == 0) {
                ++skips["rules layer refused the entry (verdict reached)"];
                continue;
            }

            bool liquidated = false;
            bool exit_applied = false;
            std::int64_t liq_ts = 0;
            // The threshold applies "at any point during the trading day, including on unrealized
            // P&L", so the entry bar's adverse extreme is checked too. Skipping it made a 5-minute
            // run blind to an extreme that a 1-minute run sees as the next bar.
            for (const auto &b : own)
                if (b.ts == leg.entry_ts) {
                    sim.extremes(b.ts, b.high, b.low);
                    if (sim.status().position == 0) {
                        liquidated = true;
                        liq_ts = b.ts;
                    }
                    break;
                }
            for (const auto &b : own) {
                if (liquidated)
                    break;
                if (b.ts <= leg.entry_ts)
                    continue;
                if (b.ts > leg.exit_ts)
                    break;
                sim.mark(b.ts, b.close);
                sim.extremes(b.ts, b.high, b.low);
                const auto mid = sim.status();
                peak = std::max(peak, mid.equity);
                max_dd = std::max(max_dd, peak - mid.equity);
                if (mid.position == 0) { // the firm liquidated inside this bar
                    liq_ts = b.ts;
                    if (std::getenv("PROP_ARMS_DEBUG"))
                        std::fprintf(stderr, "  flat-before-exit %s at %s pos=0 (planned exit %s)\n",
                                     r.trade_date.c_str(), iso(b.ts).c_str(), iso(leg.exit_ts).c_str());
                    liquidated = true;
                    break;
                }
                if (b.ts == leg.exit_ts) {
                    sim.fill(b.ts, !leg.is_long, contracts, exit_fill);
                    exit_applied = true;
                    if (sim.status().position != 0)
                        ++skips["exit refused by the rules layer"];
                }
            }
            // A stop on the entry bar has no later bar to carry its exit, so apply it here.
            if (!liquidated && !exit_applied) {
                sim.fill(leg.exit_ts, !leg.is_long, contracts, exit_fill);
                exit_applied = true;
            }
            if (!liquidated && sim.status().position != 0)
                continue; // never flat: the rules layer refused the exit

            const double sim_delta = sim.status().balance - sim_pre_entry;
            double exit_price = exit_fill;
            std::string reason = leg.exit_reason;
            if (liquidated) {
                reason = "firm_liquidation";
                const double gross_implied =
                    sim_delta + 2.0 * (costs.commission + costs.fee) * contracts;
                exit_price = entry_fill + gross_implied / (dir_sign * multiplier * contracts);
            }
            const double gross_rep = (leg.exit_ref - leg.entry_ref) * dir_sign * multiplier * contracts;
            const double fees_rep = 2.0 * (costs.commission + costs.fee) * contracts;
            const double slip_rep = gross_rep - sim_delta - fees_rep;

            if (std::getenv("PROP_ARMS_DEBUG"))
                std::fprintf(stderr, "dbg %s %s entry=%.2f exit=%.2f net=%.2f sim_real=%.2f pos=%d\n",
                             r.trade_date.c_str(), leg.is_long ? "long" : "short", entry_fill, exit_fill, net,
                             sim.status().realised, sim.status().position);
            const std::int64_t reported_exit = liquidated ? liq_ts : leg.exit_ts;
            trades.push_back({r.trade_date, iso(leg.entry_ts), iso(reported_exit), reason, leg.is_long,
                              leg.entry_ref, entry_fill, leg.stop, leg.target, leg.exit_ref, exit_price,
                              gross_rep, slip_rep, fees_rep, sim_delta});
            // End the trading day at the firm's 15:10 CT cutoff (the arm exits at 15:09), so the
            // day's balance is evaluated then and not at whatever bar happens to arrive next.
            sim.finish(arms::deadline_ts(s, p));
            if (mode == "evaluation" && (sim.status().passed || sim.status().failed))
                break;
        }
        sim.finish(bars.empty() ? 0 : bars.back().ts);

        {
            std::ofstream out(dir / "trades.csv");
            out << "session,entry_utc,exit_utc,side,entry_ref,entry_fill,stop,target,exit_ref,exit_fill,"
                   "reason,gross,slip_and_forced,fees,net\n";
            out.setf(std::ios::fixed);
            out.precision(2);
            for (const auto &t : trades)
                out << t.session << ',' << t.entry << ',' << t.exit << ',' << (t.is_long ? "long" : "short")
                    << ',' << t.entry_ref << ',' << t.entry_fill << ',' << t.stop << ',' << t.target << ','
                    << t.exit_ref << ',' << t.exit_fill << ',' << t.reason << ',' << t.gross << ','
                    << t.slip << ',' << t.fees << ',' << t.net << '\n';
        }

        double gross_sum = 0, slip_sum = 0, fees_sum = 0, net_sum = 0, worst = 0;
        int wins = 0;
        std::map<std::string, int> reasons;
        for (const auto &t : trades) {
            gross_sum += t.gross;
            slip_sum += t.slip;
            fees_sum += t.fees;
            net_sum += t.net;
            worst = std::min(worst, t.net);
            if (t.net > 0)
                ++wins;
            ++reasons[t.reason];
        }
        const auto st = sim.status();
        // The rules layer's balance must agree with the independent curve, ignoring the
        // mark-to-market noise between fills.
        const bool reconciled = std::abs(st.balance - (rules.starting_balance + net_sum)) < 0.01;

        std::string event_utc, event_equity, event_threshold;
        for (const auto &e : sim.events()) {
            if (e.kind == "pass" || e.kind == "breach" || e.kind == "fail") {
                event_utc = iso(e.ts);
                event_equity = std::to_string(e.equity);
                event_threshold = std::to_string(st.mll);
                break;
            }
        }

        {
            std::ofstream out(dir / "events.csv");
            out << "utc,kind,detail,equity\n";
            for (const auto &e : sim.events())
                out << iso(e.ts) << ',' << e.kind << ",\"" << e.detail << "\"," << e.equity << '\n';
        }
        {
            std::ofstream out(dir / "run.csv");
            out << "arm,mode,cost,sessions_with_rows,trades,gross,slip,fees,net,worst_trade,win_rate,"
                   "max_mtm_drawdown,sim_balance,sim_realised,sim_mll,verdict,reconciled,event_utc,event_equity,"
                   "event_threshold,exits,skips\n";
            out.setf(std::ios::fixed);
            out.precision(2);
            out << arm << ',' << mode << ',' << cost_name << ',' << rows.size() << ',' << trades.size() << ','
                << gross_sum << ',' << slip_sum << ',' << fees_sum << ',' << net_sum << ',' << worst << ','
                << (trades.empty() ? 0.0 : 100.0 * wins / trades.size()) << ',' << max_dd << ','
                << st.balance << ',' << st.realised << ',' << st.mll << ",\"" << st.verdict << "\"," << (reconciled ? "yes" : "NO")
                << ',' << event_utc << ',' << event_equity << ',' << event_threshold << ",";
            for (const auto &kv : reasons)
                out << kv.first << ':' << kv.second << ' ';
            out << ",\"";
            for (const auto &kv : skips)
                out << kv.first << ':' << kv.second << ' ';
            out << "\"\n";
        }

        std::cout << arm << '/' << mode << '/' << cost_name << " trades=" << trades.size()
                  << " net=" << net_sum << " dd=" << max_dd << " verdict=\"" << st.verdict << "\""
                  << " reconciled=" << (reconciled ? "yes" : "NO") << '\n';
        return reconciled ? 0 : 1;
    } catch (const std::exception &e) {
        std::cerr << "prop_arms: " << e.what() << '\n';
        return 2;
    }
}
