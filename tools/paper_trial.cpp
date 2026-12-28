// Dry-run and status for the MNQ paper trial.
//
// This tool has NO broker attached. It cannot submit anything: it reads a config, prints the
// gates, and (with --dry-run) turns a received signal into an audited order intent and runs the
// exact risk check an armed submission would use. The only code that can call Broker::submit is
// PaperTrader, and nothing in this binary holds one.
#include "PaperTrial.hpp"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <ctime>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace algo;
using namespace algo::paper;

namespace {

std::int64_t to_epoch(const std::string &s) {
    std::tm tm{};
    std::istringstream ss(s);
    ss >> std::get_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
    if (ss.fail())
        return 0;
    return timegm(&tm);
}

std::string iso(std::int64_t t) {
    std::time_t tt = static_cast<std::time_t>(t);
    std::tm tm{};
    gmtime_r(&tt, &tm);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

struct Row {
    std::string date, open_utc, close_utc;
    int expected{};
};

std::vector<Row> read_schedule(const std::string &path) {
    std::vector<Row> rows;
    std::ifstream in(path);
    std::string line;
    std::getline(in, line);
    auto split = [](const std::string &l) {
        std::vector<std::string> out;
        std::stringstream ss(l);
        std::string item;
        while (std::getline(ss, item, ','))
            out.push_back(item);
        return out;
    };
    const auto head = split(line);
    auto col = [&](const std::string &name) {
        for (std::size_t i = 0; i < head.size(); ++i)
            if (head[i] == name)
                return static_cast<int>(i);
        return -1;
    };
    const int c_date = col("trade_date"), c_open = col("open_utc"), c_close = col("close_utc"),
              c_exp = col("expected_1min_bars");
    if (c_date < 0 || c_open < 0 || c_close < 0)
        return rows;
    while (std::getline(in, line)) {
        if (line.empty())
            continue;
        const auto v = split(line);
        if (static_cast<int>(v.size()) <= std::max({c_date, c_open, c_close}))
            continue;
        rows.push_back({v[c_date], v[c_open], v[c_close], c_exp >= 0 ? std::stoi(v[c_exp]) : 0});
    }
    return rows;
}

// Observations in the shadow's format. Only the fields a decision needs.
std::vector<shadow::ObservedBar> read_observations(const std::string &path) {
    std::vector<shadow::ObservedBar> out;
    std::ifstream in(path);
    std::string line;
    std::ifstream peek(path);
    std::getline(peek, line);
    std::vector<std::string> head;
    {
        std::stringstream ss(line);
        std::string item;
        while (std::getline(ss, item, ','))
            head.push_back(item);
    }
    auto col = [&](const std::string &n) {
        for (std::size_t i = 0; i < head.size(); ++i)
            if (head[i] == n)
                return static_cast<int>(i);
        return -1;
    };
    const int c_mts = col("market_ts"), c_obs = col("observed_utc"), c_o = col("open"), c_h = col("high"),
              c_l = col("low"), c_c = col("close"), c_con = col("contract");
    if (c_mts < 0 || c_obs < 0 || c_o < 0)
        return out;
    std::getline(in, line); // header
    while (std::getline(in, line)) {
        if (line.empty())
            continue;
        std::vector<std::string> v;
        std::stringstream ss(line);
        std::string item;
        while (std::getline(ss, item, ','))
            v.push_back(item);
        if (static_cast<int>(v.size()) <= std::max({c_mts, c_obs, c_o, c_h, c_l, c_c}))
            continue;
        shadow::ObservedBar b;
        b.market_ts = to_epoch(v[c_mts]);
        b.observed_utc = to_epoch(v[c_obs]);
        b.open = std::stod(v[c_o]);
        b.high = std::stod(v[c_h]);
        b.low = std::stod(v[c_l]);
        b.close = std::stod(v[c_c]);
        b.contract = c_con >= 0 ? v[c_con] : "";
        if (b.market_ts <= 0 || b.observed_utc <= 0)
            continue;
        out.push_back(b);
    }
    return out;
}

// The frozen arms, exactly as tools/prop_shadow.cpp builds them. Not a tuning surface.
arms::ArmParams params_for(const std::string &arm) {
    arms::ArmParams p;
    if (arm == "orb" || arm == "combined") {
        p.breakout = true;
        p.range_start = 930;
        p.range_minutes = 60;
        p.long_only = false;
        p.target_r = 2;
    } else {
        p.breakout = false;
        p.entry_offset = 990;
        p.stop_points = 50;
        p.target_r = 2;
    }
    return p;
}

// A broker that cannot connect and cannot send. dry_run() never calls submit(); if that ever
// changed, this throws instead of reaching a gateway.
struct NoBroker : Broker {
    void connect() override {}
    void disconnect() override {}
    bool ready() const override { return false; }
    void submit(const Order &) override { throw std::runtime_error("paper_trial has no broker: submission is impossible"); }
    void cancel(OrderId) override { throw std::runtime_error("paper_trial has no broker"); }
    void request_snapshot() override {}
    void poll() override {}
    void set_callbacks(BrokerCallbacks) override {}
};

} // namespace

int main(int argc, char **argv) {
    std::map<std::string, std::string> args;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--status" || a == "--check" || a == "--clear-kill" || a == "--dry-run")
            args[a] = "1";
        else if (i + 1 < argc)
            args[a] = argv[++i];
    }
    if (!args.contains("--config")) {
        std::cerr << "usage: paper_trial --config FILE [--status | --check | --kill REASON | --clear-kill]\n"
                     "       paper_trial --config FILE --dry-run --observations FILE --schedule FILE\n"
                     "                    --session YYYY-MM-DD [--arm orb] [--as-of UTC|now] [--audit FILE]\n";
        return 2;
    }
    const TrialConfig cfg = load_trial_config(args["--config"]);
    const std::string account = args.contains("--account") ? args["--account"] : "";
    const std::string audit = args.contains("--audit") ? args["--audit"] : "";

    if (args.contains("--kill")) {
        engage_kill_switch(cfg.kill_file, iso(std::time(nullptr)) + " " + args["--kill"]);
        std::cout << "kill switch engaged: " << cfg.kill_file << "\n";
        return 0;
    }
    if (args.contains("--clear-kill")) {
        std::error_code ec;
        const bool removed = std::filesystem::remove(cfg.kill_file, ec);
        std::cout << (removed ? "kill switch cleared" : "no kill switch present") << "\n";
        return 0;
    }
    if (args.contains("--status")) {
        std::cout << "arm:            " << cfg.arm << "\n";
        std::cout << "contract:       " << cfg.symbol << " con_id " << cfg.con_id << " " << cfg.exchange
                  << " " << cfg.currency << " mult " << cfg.multiplier << " tick " << cfg.tick_size << "\n";
        std::cout << "armed:          " << (cfg.armed ? "YES" : "no") << "  (this tool cannot submit regardless)\n";
        std::cout << "kill switch:    " << (kill_switch_active(cfg.kill_file) ? "ENGAGED" : "clear") << "\n";
        std::cout << "quantity:       " << cfg.quantity << "  max position " << cfg.max_position_contracts << "\n";
        std::cout << "max notional:   " << cfg.max_order_notional << "  max daily loss " << cfg.max_daily_loss
                  << "  stale cutoff " << cfg.stale_cutoff_s << " s\n";
        std::cout << "window:         "
                  << (cfg.use_exchange_time ? cfg.window_start_ct + "-" + cfg.window_end_ct + " CT (America/Chicago, DST-aware)"
                                            : cfg.window_start_utc + "-" + cfg.window_end_utc + " UTC") << "\n";
        std::cout << "allowlist:      ";
        for (const auto &a : cfg.allowed_accounts)
            std::cout << mask_account(a) << " ";
        std::cout << "\n";
        return 0;
    }
    if (args.contains("--check")) {
        const auto lim = limits_configured(cfg);
        std::cout << "limits:   " << (lim.allowed ? "configured" : ("NOT READY: " + lim.reason)) << "\n";
        std::cout << "armed:    " << (cfg.armed ? "yes" : "no") << "\n";
        std::cout << "kill:     " << (kill_switch_active(cfg.kill_file) ? "ENGAGED" : "clear") << "\n";
        std::cout << "window:   " << (in_window(cfg, std::time(nullptr)) ? "open now" : "closed now") << "\n";
        std::cout << "environment: not checked here (this tool has no broker); arming also needs a live DU\n"
                     "             paper account confirmed by managedAccounts\n";
        return lim.allowed ? 0 : 1;
    }
    if (args.contains("--dry-run")) {
        if (!args.contains("--observations") || !args.contains("--schedule") || !args.contains("--session")) {
            std::cerr << "--dry-run needs --observations, --schedule and --session\n";
            return 2;
        }
        const auto rows = read_schedule(args["--schedule"]);
        const std::string session = args["--session"];
        const Row *row = nullptr;
        for (const auto &r : rows)
            if (r.date == session)
                row = &r;
        if (!row) {
            std::cerr << "session " << session << " is not in the schedule\n";
            return 2;
        }
        const std::int64_t now = args.contains("--as-of") && args["--as-of"] != "now" ? to_epoch(args["--as-of"])
                                                                                   : std::time(nullptr);
        arms::SessionInfo s;
        s.trade_date = row->date;
        s.open_ts = to_epoch(row->open_utc);
        s.close_ts = to_epoch(row->close_utc);
        const auto obs = read_observations(args["--observations"]);
        const std::string arm = args.contains("--arm") ? args["--arm"] : cfg.arm;
        const auto sig = signal_from_received(obs, s, params_for(arm), arm, now);
        if (!sig) {
            std::cout << "no signal for " << session << " on arm " << arm << " as of " << iso(now) << "\n";
            return 0;
        }
        // Latest received bar close as the price reference for this dry run. It is a delayed
        // historical bar, so it can size a hypothetical intent and can never be a fill.
        double px = sig->price_then;
        std::int64_t px_ts = sig->decision_utc;
        for (const auto &b : obs)
            if (b.observed_utc <= now && b.market_ts >= s.open_ts && b.market_ts < s.close_ts &&
                b.market_ts >= px_ts) {
                px = b.close;
                px_ts = b.market_ts;
            }
        PriceMark mark;
        mark.price = px;
        mark.source = PriceSource::Delayed;
        mark.as_of_s = px_ts;

        const std::string outdir = args.contains("--out") ? args["--out"] : "results/paper-trial";
        std::filesystem::create_directories(outdir);
        const std::string journal_path = args.contains("--journal") ? args["--journal"] : outdir + "/orders.journal";
        const std::string audit_path = audit.empty() ? outdir + "/audit.jsonl" : audit;
        EventJournal journal(journal_path);
        ExecLimits ex;
        ex.allowed_accounts = cfg.allowed_accounts;
        ex.max_order_notional = cfg.max_order_notional;
        ex.max_position_contracts = cfg.max_position_contracts;
        ex.max_daily_realized_loss = cfg.max_daily_loss;
        ex.price_policy.max_delayed_age_s = cfg.stale_cutoff_s;
        NoBroker none;
        std::string why;
        ExecCheck chk;
        try {
            PaperTrader trader(none, journal, ex, cfg, account, audit_path);
            trader.open();
            chk = trader.dry_run(*sig, mark, now, why);
        } catch (const std::exception &e) {
            std::cout << "dry run refused before any decision: " << e.what() << "\n";
            std::cout << "outcome  nothing was created, sent or acknowledged\n";
            return 1;
        }

        std::cout << "signal   arm " << sig->arm << " session " << sig->session << " side "
                  << (sig->side == Side::Buy ? "long" : "short") << "\n";
        std::cout << "decision " << iso(sig->decision_utc) << " (bar " << iso(sig->trigger_market_ts)
                  << " first received then)\n";
        std::cout << "price    " << px << " delayed, as of " << iso(px_ts) << ", age " << (now - px_ts) << " s\n";
        std::cout << "quantity " << cfg.quantity << " contract " << cfg.symbol << " con_id " << cfg.con_id << "\n";
        std::cout << "notional " << chk.notional << "  risk: " << (chk.allowed ? "allowed" : ("refused: " + chk.reason)) << "\n";
        const auto lim = limits_configured(cfg);
        std::cout << "limits   " << (lim.allowed ? "configured" : ("not ready: " + lim.reason)) << "\n";
        std::cout << "kill     " << (kill_switch_active(cfg.kill_file) ? "ENGAGED" : "clear") << "\n";
        std::cout << "gates    " << (why.empty() ? "all clear (would submit only if a broker were attached)" : why) << "\n";
        std::cout << "outcome  dry run only: no order was created, sent or acknowledged\n";
        std::cout << "audit    " << audit_path << "\n";
        return 0;
    }
    std::cerr << "nothing to do: pass --status, --check, --dry-run, --kill or --clear-kill\n";
    return 2;
}
