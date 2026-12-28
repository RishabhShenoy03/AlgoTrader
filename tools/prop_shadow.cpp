// Forward shadow runner. Consumes bars that carry a real observation timestamp (when this
// process first saw them) and keeps three things strictly apart:
//
//   retrospective  what the original backtest would have assumed from complete bars - a
//                  reference, not evidence about the market
//   prospective    when the delayed feed actually made the signal knowable, using only bars
//                  whose observed_utc is at or before the decision
//   execution      UNKNOWN. A delayed historical bar describes an interval ten minutes old; it
//                  cannot price a fill. Nothing here invents one.
//
// No broker, no network, no orders. Every record is marked hypothetical.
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
#include <iterator>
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

bool outcome_flag(const std::filesystem::path &p, const std::string &needle) {
    std::ifstream in(p);
    if (!in)
        return false;
    const std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return s.find(needle) != std::string::npos;
}

std::vector<std::string> split_csv(const std::string &line) {
    std::vector<std::string> v;
    std::istringstream ss(line);
    std::string f;
    while (std::getline(ss, f, ',')) {
        if (!f.empty() && f.back() == '\r')
            f.pop_back();
        v.push_back(f);
    }
    return v;
}

} // namespace

int main(int argc, char **argv) {
    try {
        const auto config_path = args(argc, argv, "--config");
        const auto schedule_path = args(argc, argv, "--schedule");
        const auto obs_path = args(argc, argv, "--observations");
        const auto arm = args(argc, argv, "--arm", "orb");
        const auto cost_name = args(argc, argv, "--cost", "base");
        const auto out_root = args(argc, argv, "--out", "results/shadow");
        const auto as_of_s = args(argc, argv, "--as-of", "now");
        const int contracts = std::stoi(args(argc, argv, "--contracts", "1"));
        const std::int64_t grace_s = std::stoll(args(argc, argv, "--grace-minutes", "60")) * 60;
        if (config_path.empty() || schedule_path.empty() || obs_path.empty()) {
            std::cerr << "usage: prop_shadow --config FILE --schedule CSV --observations CSV --arm "
                         "monday|orb|combined|control [--cost base|stressed] "
                         "[--as-of YYYY-MM-DDTHH:MM:SSZ|now] --out DIR\n"
                         "  observations need: market_ts,observed_utc,open,high,low,close,contract\n";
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
                auto v = split_csv(line);
                if (v.size() < 4)
                    continue;
                rows.push_back({v[0], v[1], v[2], v[3]});
            }
        }

        std::vector<shadow::ObservedBar> obs;
        {
            int file_index = 0;
            auto load_file = [&](const std::string &path) {
            ++file_index;
            std::ifstream in(path);
            if (!in)
                throw std::runtime_error("cannot open observations: " + path);
            std::string line;
            std::getline(in, line);
            const auto head = split_csv(line);
            auto col = [&](std::initializer_list<const char *> names) {
                for (std::size_t i = 0; i < head.size(); ++i)
                    for (const char *n : names)
                        if (head[i] == n)
                            return i;
                throw std::runtime_error("observations: missing column");
            };
            const auto i_m = col({"market_ts", "date", "timestamp"});
            const auto i_o = col({"observed_utc"});
            const auto i_op = col({"open"}), i_hi = col({"high"}), i_lo = col({"low"}),
                       i_cl = col({"close"});
            const auto i_c = col({"contract"});
            while (std::getline(in, line)) {
                if (line.empty())
                    continue;
                auto v = split_csv(line);
                if (v.size() <= std::max({i_m, i_o, i_op, i_hi, i_lo, i_cl, i_c}))
                    continue;
                shadow::ObservedBar b;
                b.market_ts = parse_utc(v[i_m]);
                b.observed_utc = parse_utc(v[i_o]);
                b.open = std::stod(v[i_op]);
                b.high = std::stod(v[i_hi]);
                b.low = std::stod(v[i_lo]);
                b.close = std::stod(v[i_cl]);
                b.contract = v[i_c];
                b.origin = file_index - 1;
                obs.push_back(b);
            }
            };
            std::size_t pos = 0;
            while (pos <= obs_path.size()) {
                const auto comma = obs_path.find(',', pos);
                const auto one =
                    obs_path.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
                if (!one.empty())
                    load_file(one);
                if (comma == std::string::npos)
                    break;
                pos = comma + 1;
            }
        }
        if (obs.empty())
            throw std::runtime_error("no observations");
        // The bar interval, from the labels themselves.
        std::map<std::int64_t, int> hist;
        {
            std::vector<std::int64_t> ts;
            for (const auto &b : obs)
                ts.push_back(b.market_ts);
            std::sort(ts.begin(), ts.end());
            ts.erase(std::unique(ts.begin(), ts.end()), ts.end());
            for (std::size_t i = 1; i < ts.size(); ++i) {
                const auto d = ts[i] - ts[i - 1];
                if (d > 0 && d <= 3600)
                    ++hist[d];
            }
        }
        std::int64_t interval = 60;
        int best = -1;
        for (const auto &[d, n] : hist)
            if (n > best) {
                interval = d;
                best = n;
            }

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
        auto done = [&](const std::string &date) {
            return std::filesystem::exists(dir / "sessions" / date / "outcome.json");
        };

        prop::Simulator sim(rules, obs.front().market_ts);
        const double multiplier = rules.tick_value / rules.tick_size;
        const double slip_pts = costs.slip_ticks * costs.tick_size;
        const double fees = 2.0 * (costs.commission + costs.fee) * contracts;

        // One row per session, rebuilt from this map at the end: a repaired session replaces its
        // row rather than appending a second one.
        std::map<std::string, std::string> ledger_rows;
        {
            std::ifstream in(dir / "ledger.csv");
            std::string line;
            std::getline(in, line);
            while (std::getline(in, line)) {
                if (line.empty())
                    continue;
                auto v = split_csv(line);
                if (!v.empty())
                    ledger_rows[v[0]] = line;
            }
        }

        int processed = 0, already = 0, not_yet = 0, skipped = 0, repaired = 0;
        std::vector<shadow::ObservedBar> own;

        for (const auto &r : rows) {
            arms::SessionInfo s;
            s.trade_date = r.trade_date;
            s.open_ts = parse_utc(r.open_utc);
            s.close_ts = parse_utc(r.close_utc);
            s.label = r.label;
            s.weekday = weekday_of(r.trade_date);

            // ---- gather this session's bars, grouped by contract ---------------------------
            std::map<std::string, std::vector<shadow::ObservedBar>> by_contract;
            for (const auto &b : obs)
                if (b.market_ts >= s.open_ts && b.market_ts < s.close_ts)
                    by_contract[b.contract].push_back(b);
            const std::int64_t expected = (s.close_ts - s.open_ts) / interval;

            auto tidy = [](std::vector<shadow::ObservedBar> v) {
                std::sort(v.begin(), v.end(), [](const auto &a, const auto &b) {
                    return a.market_ts != b.market_ts ? a.market_ts < b.market_ts
                                                      : a.observed_utc < b.observed_utc;
                });
                v.erase(std::unique(v.begin(), v.end(), [](const auto &a, const auto &b) {
                            return a.market_ts == b.market_ts;
                        }),
                        v.end());
                return v;
            };

            // Completeness is the exact expected minute grid, not a row count: every timestamp
            // open + k*interval must be present, once. Duplicates collapse, off-grid bars are
            // counted separately and never stand in for a missing minute.
            auto coverage = [&](const std::vector<shadow::ObservedBar> &v) {
                return shadow::covered_bars(v, s.open_ts, s.close_ts, interval);
            };

            // A session's own feed (origin 0) decides it when one contract there holds every
            // expected bar. An auxiliary feed is used only to complete a session the primary
            // feed cannot, and two full sessions of different contracts are ambiguous.
            bool reconstructed = false, ambiguous = false;
            std::string contract_used;
            own.clear();
            auto complete_in = [&](int origin) {
                std::vector<std::string> full;
                for (auto &[name, v] : by_contract) {
                    std::vector<shadow::ObservedBar> only;
                    for (const auto &b : v)
                        if (origin < 0 || b.origin == origin)
                            only.push_back(b);
                    if (!only.empty() && coverage(only) == expected)
                        full.push_back(name);
                }
                return full;
            };
            auto take = [&](const std::string &name, int origin) {
                std::vector<shadow::ObservedBar> only;
                for (const auto &b : by_contract[name])
                    if (origin < 0 || b.origin == origin)
                        only.push_back(b);
                own = tidy(only);
            };
            const auto primary_full = complete_in(0);
            if (primary_full.size() == 1) {
                contract_used = primary_full[0];
                take(contract_used, 0);
            } else {
                const auto any_full = complete_in(-1); // -1 means: ignore origin, use the union
                if (any_full.size() == 1) {
                    contract_used = any_full[0];
                    take(contract_used, -1);
                    reconstructed = true;
                } else if (!any_full.empty()) {
                    ambiguous = true;
                }
            }
            // No contract covers the grid. Report the best-covered one so the record shows what
            // actually arrived, but trade nothing: an incomplete session stays out of the
            // performance accounting until a later poll repairs it.
            bool short_session = false;
            if (contract_used.empty()) {
                std::string best;
                std::int64_t best_n = -1;
                for (auto &[name, v] : by_contract) {
                    const auto n = coverage(v);
                    if (n > best_n) {
                        best_n = n;
                        best = name;
                    }
                }
                if (!best.empty()) {
                    contract_used = best;
                    take(best, -1);
                }
                short_session = true;
            }
            // Mixed means the session's own feed carried more than one contract. An auxiliary
            // feed holding the next contract is not mixing - it is the roll rule's volume data.
            int primary_contracts = 0;
            for (const auto &[name, v] : by_contract)
                for (const auto &b : v)
                    if (b.origin == 0) {
                        ++primary_contracts;
                        break;
                    }
            const bool mixed = primary_contracts > 1;
            const bool unusable = contract_used.empty();

            const std::int64_t received = coverage(own);
            const std::int64_t off_grid =
                static_cast<std::int64_t>(tidy(own).size()) - received;
            const auto fd = shadow::finalize_decision(expected, received, as_of, s.close_ts, grace_s);
            const bool recorded = done(r.trade_date);
            const bool recorded_complete =
                recorded && outcome_flag(dir / "sessions" / r.trade_date / "outcome.json",
                                         "\"data_complete\": true");
            if (!fd.finalize) {
                ++not_yet;
                continue;
            }
            const bool repair = shadow::needs_repair(recorded_complete, fd.complete) && recorded;
            const bool replay = recorded && !repair;
            if (replay)
                ++already;
            if (repair)
                ++repaired;

            const std::string meta =
                std::string("  \"bars_off_grid\": ") + std::to_string(off_grid) + ",\n" +
                "  \"contract\": \"" + contract_used + "\",\n" +
                "  \"mixed_session\": " + (mixed ? "true" : "false") + ",\n" +
                "  \"reconstructed_single_contract\": " + (reconstructed ? "true" : "false") +
                ",\n" + "  \"finalize_reason\": \"" + fd.why + "\"" +
                (repair ? ",\n  \"repaired_utc\": \"" + iso(as_of) + "\"" : "") +
                (repair ? ",\n  \"original_data_complete\": false" : "");

            arms::ArmParams p;
            if (arm == "monday" && s.weekday != 1) {
                if (!replay) {
                    const auto sdir0 = dir / "sessions" / r.trade_date;
                    std::filesystem::create_directories(sdir0);
                    std::ofstream f(sdir0 / "outcome.json");
                    f << "{\n  \"session\": \"" << r.trade_date << "\",\n  \"arm\": \"" << arm
                      << "\",\n  \"hypothetical\": true,\n  \"traded\": false,\n  \"skip\": \"not a Monday\",\n"
                      << "  \"bars_expected\": " << expected << ",\n  \"bars_received\": " << received
                      << ",\n  \"data_complete\": " << (expected == received ? "true" : "false") << ",\n"
                      << meta << "\n}\n";
                    ledger_rows[r.trade_date] =
                        r.trade_date + "," + arm + ",no_trade,,,unknown,not a Monday";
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

            // ---- retrospective reference: complete bars, exactly as the backtest saw them ----
            std::vector<arms::Bar> retro;
            retro.reserve(own.size());
            for (const auto &b : own)
                retro.push_back({b.market_ts, b.open, b.high, b.low, b.close});
            const auto leg = arms::plan(retro, s, p);
            const std::int64_t dl = arms::deadline_ts(s, p);

            // ---- prospective: only what had been received ---------------------------------
            const auto rp = shadow::replay_session(own, s, p, interval);
            const auto dv = shadow::deadline_view(own, dl);
            const auto missing = shadow::missing_market_ts(own, s.open_ts, s.close_ts, interval);

            const auto sdir = dir / "sessions" / r.trade_date;
            std::filesystem::create_directories(sdir);

            if (!replay) {
                std::ofstream f(sdir / "bars_meta.csv");
                f << "market_ts,observed_utc,staleness_s,contract,source\n";
                for (const auto &b : own)
                    f << iso(b.market_ts) << ',' << iso(b.observed_utc) << ','
                      << (b.observed_utc - b.market_ts) << ',' << b.contract << ",delayed_historical\n";
            }

            if (!rp.signal || short_session) {
                if (replay) {
                    sim.finish(dl);
                    continue;
                }
                ++skipped;
                {
                    // The backtest may still have traded this session from complete bars. Report
                    // both, so a feed gap is visible as a difference rather than a silent skip.
                    const bool retro_traded = leg.traded;
                    const double retro_net =
                        retro_traded ? (leg.exit_ref - leg.entry_ref) * (leg.is_long ? 1.0 : -1.0) *
                                               multiplier * contracts -
                                           slip_pts * 2.0 * multiplier * contracts - fees
                                     : 0.0;
                    std::ofstream f(sdir / "outcome.json");
                    f << "{\n  \"session\": \"" << r.trade_date << "\",\n  \"arm\": \"" << arm
                      << "\",\n  \"hypothetical\": true,\n  \"traded\": false,\n  \"skip\": \""
                      << (short_session ? "bars missing after the grace period; excluded until repaired"
                                        : rp.why)
                      << "\",\n  \"retrospective_traded\": " << (retro_traded ? "true" : "false")
                      << ",\n  \"retrospective_net\": " << q(retro_net)
                      << ",\n  \"bars_expected\": " << expected << ",\n  \"bars_received\": " << received
                      << ",\n  \"bars_missing\": " << missing.size() << ",\n  \"data_complete\": "
                      << (expected == received ? "true" : "false") << ",\n  \"deadline_bar_held\": \""
                      << (dv.any ? iso(dv.latest_market_ts) : "") << "\",\n  \"deadline_staleness_s\": "
                      << dv.staleness_s << ",\n  \"execution\": \"unknown\",\n"
                      << "  \"note\": \"the backtest would have traded; the delayed feed could not form the signal\",\n"
                      << meta << "\n}\n";
                }
                ledger_rows[r.trade_date] =
                    r.trade_date + "," + arm + ",no_trade,,,unknown," +
                    (short_session ? "bars missing after the grace period" : rp.why);
                sim.finish(dl);
                continue;
            }

            // Side, from the trigger bar the replay actually saw.
            const shadow::ObservedBar *trig = nullptr;
            for (const auto &b : own)
                if (b.market_ts == rp.trigger_market_ts) {
                    trig = &b;
                    break;
                }
            const bool is_long = p.breakout ? (trig && trig->high > rp.range_high) : true;
            const double dir_sign = is_long ? 1.0 : -1.0;
            const bool agrees = leg.traded && leg.entry_ts == rp.trigger_market_ts;
            const double retro_entry = agrees ? leg.entry_ref : rp.trigger_close;
            const double retro_exit = agrees ? leg.exit_ref : rp.trigger_close;
            const double retro_net =
                agrees ? (retro_exit - retro_entry) * dir_sign * multiplier * contracts -
                             slip_pts * 2.0 * multiplier * contracts - fees
                       : 0.0;
            // Signed against the trade: positive means the price known at decision time was
            // worse than the level the backtest assumed.
            const double signed_diff = shadow::signed_adverse(rp.trigger_close, retro_entry, is_long);

            if (!replay) {
                std::ofstream f(sdir / "signals.csv");
                f << "session,arm,kind,side,trigger_bar_utc,signal_knowable_utc,price_then,level,"
                     "signed_diff_points,abs_diff_points,note\n";
                // Retrospective: the backtest's own view.
                f << r.trade_date << ',' << arm << ",retrospective," << (is_long ? "long" : "short")
                  << ',' << (leg.traded ? iso(leg.entry_ts) : "") << ','
                  << (leg.traded ? iso(leg.entry_ts) + "" : "") << ',' << q(rp.trigger_close) << ','
                  << q(retro_entry) << ',' << q(signed_diff) << ',' << q(std::fabs(signed_diff))
                  << ",backtest assumes the fill at the level; not evidence about the market\n";
                // Prospective: when the delayed feed made it knowable.
                f << r.trade_date << ',' << arm << ",prospective," << (is_long ? "long" : "short")
                  << ',' << iso(rp.trigger_market_ts) << ',' << iso(rp.signal_utc) << ','
                  << q(rp.trigger_close) << ',' << q(retro_entry) << ',' << q(signed_diff) << ','
                  << q(std::fabs(signed_diff)) << ",price is the trigger bar's close, "
                  << (rp.signal_utc - rp.trigger_market_ts) << "s old when first held\n";
            }

            if (!replay) {
                std::ofstream f(sdir / "execution.csv");
                f << "session,arm,status,reason,price,source\n";
                f << r.trade_date << ',' << arm
                  << ",unknown,no independently timestamped executable price; a delayed bar "
                     "describes an interval already past,,delayed_historical\n";
            }

            if (!replay) {
                std::ofstream f(sdir / "orders.csv");
                f << "session,arm,hypothetical,side,contracts,entry_level,stop,target,deadline_utc,"
                     "validity\n";
                f << r.trade_date << ',' << arm << ",yes," << (is_long ? "buy" : "sell") << ','
                  << contracts << ',' << q(retro_entry) << ',' << q(agrees ? leg.stop : 0.0) << ','
                  << q(agrees ? leg.target : 0.0) << ',' << iso(dl) << ",reference only - not sent\n";
            }

            // ---- retrospective accounting (labelled) --------------------------------------
            const double balance_at_entry = sim.status().balance;
            double session_low_equity = balance_at_entry;
            if (!replay && agrees) {
                std::ofstream f(sdir / "marks.csv");
                f << "utc,close,equity_retrospective\n";
                for (const auto &b : retro) {
                    if (b.ts < leg.entry_ts || b.ts > leg.exit_ts)
                        continue;
                    const double adverse = is_long ? b.low : b.high;
                    const double low_eq =
                        balance_at_entry + (adverse - retro_entry) * dir_sign * multiplier * contracts;
                    session_low_equity = std::min(session_low_equity, low_eq);
                    f << iso(b.ts) << ',' << q(b.close) << ',' << q(low_eq) << '\n';
                }
            }

            if (agrees) {
                const double entry_fill = retro_entry + dir_sign * slip_pts;
                const double exit_fill = retro_exit - dir_sign * slip_pts;
                for (const auto &b : retro) {
                    if (b.ts >= leg.entry_ts)
                        break;
                    sim.mark(b.ts, b.close);
                }
                sim.fill(leg.entry_ts, is_long, contracts, entry_fill);
                for (const auto &b : retro)
                    if (b.ts == leg.entry_ts) {
                        sim.extremes(b.ts, b.high, b.low);
                        break;
                    }
                for (const auto &b : retro) {
                    if (b.ts <= leg.entry_ts)
                        continue;
                    sim.extremes(b.ts, b.high, b.low);
                    if (b.ts >= leg.exit_ts)
                        break;
                }
                if (sim.status().position != 0)
                    sim.fill(leg.exit_ts, !is_long, contracts, exit_fill);
            }
            sim.finish(dl);
            const auto st = sim.status();

            if (!replay) {
                std::ofstream f(sdir / "outcome.json");
                f << "{\n"
                  << "  \"session\": \"" << r.trade_date << "\",\n  \"arm\": \"" << arm << "\",\n"
                  << "  \"hypothetical\": true,\n  \"traded\": true,\n"
                  << meta << ",\n  \"side\": \""
                  << (is_long ? "long" : "short") << "\",\n"
                  << "  \"execution\": \"unknown\",\n"
                  << "  \"retrospective\": {\n"
                  << "    \"entry_utc\": \"" << (agrees ? iso(leg.entry_ts) : "") << "\",\n"
                  << "    \"exit_utc\": \"" << (agrees ? iso(leg.exit_ts) : "") << "\",\n"
                  << "    \"reason\": \"" << (agrees ? leg.exit_reason : "disagrees with replay") << "\",\n"
                  << "    \"entry_level\": " << q(retro_entry) << ",\n"
                  << "    \"net\": " << q(retro_net) << ",\n"
                  << "    \"note\": \"what the backtest would have assumed; not a fill\"\n  },\n"
                  << "  \"prospective\": {\n"
                  << "    \"trigger_bar_utc\": \"" << iso(rp.trigger_market_ts) << "\",\n"
                  << "    \"signal_knowable_utc\": \"" << iso(rp.signal_utc) << "\",\n"
                  << "    \"price_then\": " << q(rp.trigger_close) << ",\n"
                  << "    \"signed_diff_points\": " << q(signed_diff) << ",\n"
                  << "    \"abs_diff_points\": " << q(std::fabs(signed_diff)) << ",\n"
                  << "    \"trigger_matches_retrospective\": " << (agrees ? "true" : "false") << ",\n"
                  << "    \"note\": \"positive signed_diff means adverse for this side\"\n  },\n"
                  << "  \"deadline\": {\n"
                  << "    \"utc\": \"" << iso(dl) << "\",\n"
                  << "    \"bar_held\": \"" << (dv.any ? iso(dv.latest_market_ts) : "") << "\",\n"
                  << "    \"price_held\": " << (dv.any ? q(dv.latest_close) : std::string("null")) << ",\n"
                  << "    \"staleness_s\": " << dv.staleness_s << ",\n"
                  << "    \"note\": \"newest bar actually received by the deadline; not executable\"\n  },\n"
                  << "  \"bars_expected\": " << expected << ",\n"
                  << "  \"bars_received\": " << received << ",\n"
                  << "  \"bars_missing\": " << missing.size() << ",\n"
                  << "  \"data_complete\": " << (expected == received ? "true" : "false") << ",\n"
                  << "  \"accounting\": \"retrospective_only\",\n"
                  << "  \"balance\": " << q(st.balance) << ",\n"
                  << "  \"threshold\": " << q(st.mll) << ",\n"
                  << "  \"verdict\": \"" << st.verdict << "\"\n}\n";
                ledger_rows[r.trade_date] =
                    r.trade_date + "," + arm + "," + (is_long ? "long" : "short") + "," +
                    (agrees ? iso(leg.entry_ts) : "") + "," + (agrees ? iso(leg.exit_ts) : "") + "," +
                    q(retro_net) + ",unknown," +
                    (agrees ? "reference computed from the level assumption"
                            : "replay disagreed with the retrospective plan");
                ++processed;
            }

            if ((st.passed || st.failed) && !replay) {
                std::ofstream f(dir / "verdict.json");
                f << "{\n  \"arm\": \"" << arm << "\",\n  \"session\": \"" << r.trade_date << "\",\n"
                  << "  \"utc\": \"" << iso(dl) << "\",\n  \"verdict\": \"" << st.verdict << "\",\n"
                  << "  \"balance\": " << q(st.balance) << ",\n  \"threshold\": " << q(st.mll)
                  << ",\n  \"hypothetical\": true,\n  \"accounting\": \"retrospective_only\"\n}\n";
            }
            if (st.passed || st.failed)
                break;
        }
        {
            std::ofstream f(dir / "ledger.csv");
            f << "session,arm,side,retro_entry_utc,retro_exit_utc,retro_net,execution,reason\n";
            for (const auto &[d, line] : ledger_rows)
                f << line << '\n';
        }

        const auto st = sim.status();
        {
            std::ofstream f(dir / "state.json");
            f << "{\n  \"arm\": \"" << arm << "\",\n  \"as_of\": \"" << iso(as_of) << "\",\n"
              << "  \"bar_interval_s\": " << interval << ",\n  \"sessions_processed\": " << processed
              << ",\n  \"sessions_already_done\": " << already << ",\n  \"sessions_not_yet_due\": "
              << not_yet << ",\n  \"sessions_skipped\": " << skipped << ",\n  \"balance\": "
              << q(st.balance) << ",\n  \"threshold\": " << q(st.mll) << ",\n  \"verdict\": \""
              << st.verdict << "\",\n  \"execution\": \"unknown\",\n  \"accounting\": "
                 "\"retrospective_only\"\n}\n";
        }
        std::cout << "arm=" << arm << " processed=" << processed << " already=" << already
                  << " not_yet=" << not_yet << " skipped=" << skipped << " retro_balance="
                  << q(st.balance) << " verdict=" << st.verdict << '\n';
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
}
