#pragma once
// MNQ paper-trial scaffolding: signal -> decision time -> order intent -> risk -> submission
// -> acknowledgement -> fill. Disarmed by default, paper-only, fails closed.
//
// Nothing here can trade: the tool built on it has no broker attached (dry run only), and the
// only object that can call Broker::submit is PaperTrader, which refuses unless
// TrialConfig::armed is true, the environment was verified as a DU paper account, every limit
// is configured, the kill switch is clear and the mark is fresh. Strategy rules are the frozen
// arms in Arms.hpp, untouched; this layer only decides whether and how a signal could be sent.
#include "Arms.hpp"
#include "Broker.hpp"
#include "EventJournal.hpp"
#include "Execution.hpp"
#include "Order.hpp"
#include "PriceSource.hpp"
#include "Shadow.hpp"
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <ctime>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace algo::paper {

// ---------- configuration --------------------------------------------------------------

struct TrialConfig {
    std::string arm{"orb"};
    std::string symbol{"MNQ"};
    long con_id{};
    std::string exchange{"CME"};
    std::string currency{"USD"};
    double multiplier{2.0};
    double tick_size{0.25};
    int quantity{1};
    int max_position_contracts{1};
    double max_order_notional{0};    // 0 = not authorised: arming refuses
    double max_daily_loss{0};        // 0 = not authorised: arming refuses
    int stale_cutoff_s{0};           // 0 = not authorised: arming refuses
    // Entry window. Exchange-local time (America/Chicago) by default: a fixed UTC window is
    // wrong by an hour across daylight saving. window_start_utc/end stay readable for old
    // configs when use_exchange_time = no.
    bool use_exchange_time{true};
    std::string window_start_ct{"08:30"};
    std::string window_end_ct{"14:00"};
    std::string window_start_utc{"13:30"};
    std::string window_end_utc{"19:00"};
    std::vector<std::string> allowed_accounts;
    std::string kill_file;
    bool armed{false};
};

inline std::string trim(const std::string &s) {
    const auto a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos)
        return "";
    const auto b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

inline std::map<std::string, std::string> read_conf(const std::string &path) {
    std::map<std::string, std::string> out;
    std::ifstream in(path);
    if (!in)
        return out;
    std::string line;
    while (std::getline(in, line)) {
        if (const auto h = line.find('#'); h != std::string::npos)
            line = line.substr(0, h);
        const auto eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        out[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
    return out;
}

inline std::vector<std::string> split_list(const std::string &s) {
    std::vector<std::string> out;
    std::stringstream ss(s);
    std::string item;
    while (std::getline(ss, item, ','))
        if (!trim(item).empty())
            out.push_back(trim(item));
    return out;
}

// Defaults are disarmed. Missing keys keep the safe value: an omitted limit stays 0, which the
// arming check treats as "not authorised", never as "unlimited".
inline TrialConfig load_trial_config(const std::string &path) {
    const auto kv = read_conf(path);
    TrialConfig c;
    auto get = [&](const std::string &k, const std::string &d = "") {
        const auto it = kv.find(k);
        return it == kv.end() ? d : it->second;
    };
    auto num = [&](const std::string &k, double d) {
        const auto v = get(k);
        return v.empty() ? d : std::stod(v);
    };
    c.arm = get("arm", c.arm);
    c.symbol = get("symbol", c.symbol);
    c.con_id = static_cast<long>(num("con_id", 0));
    c.exchange = get("exchange", c.exchange);
    c.currency = get("currency", c.currency);
    c.multiplier = num("multiplier", c.multiplier);
    c.tick_size = num("tick_size", c.tick_size);
    c.quantity = static_cast<int>(num("quantity", c.quantity));
    c.max_position_contracts = static_cast<int>(num("max_position_contracts", c.max_position_contracts));
    c.max_order_notional = num("max_order_notional", 0);
    c.max_daily_loss = num("max_daily_loss", 0);
    c.stale_cutoff_s = static_cast<int>(num("stale_cutoff_s", 0));
    c.window_start_utc = get("window_start_utc", c.window_start_utc);
    c.window_end_utc = get("window_end_utc", c.window_end_utc);
    c.window_start_ct = get("window_start_ct", c.window_start_ct);
    c.window_end_ct = get("window_end_ct", c.window_end_ct);
    c.use_exchange_time = get("use_exchange_time", c.use_exchange_time ? "yes" : "no") == "yes";
    c.allowed_accounts = split_list(get("allowed_accounts"));
    c.kill_file = get("kill_file");
    c.armed = get("armed", "no") == "yes";
    return c;
}

inline std::string mask_account(const std::string &a) {
    if (a.size() <= 4)
        return a.empty() ? "" : "***";
    return a.substr(0, 2) + std::string(a.size() - 4, '*') + a.substr(a.size() - 2);
}

// ---------- kill switch ------------------------------------------------------------------

inline bool kill_switch_active(const std::string &path) {
    if (path.empty())
        return false;
    std::error_code ec;
    return std::filesystem::exists(path, ec);
}

inline void engage_kill_switch(const std::string &path, const std::string &why) {
    std::ofstream f(path, std::ios::app);
    f << why << '\n';
}

// ---------- signal -----------------------------------------------------------------------

struct Signal {
    std::string arm, session;
    Side side{Side::Buy};
    std::int64_t decision_utc{};      // when the delayed feed made the entry knowable
    std::int64_t trigger_market_ts{}; // bar that triggered it
    double level{};                   // the level the backtest would have used
    double price_then{};              // the trigger bar's close, as received
    std::string note;
    // Exits carry a tag so they get their own durable key ("...:exit-stop"), never colliding
    // with the entry's key for the same session and side.
    std::string tag;
    OrderType type{OrderType::Market};
    std::optional<double> limit_price;
    std::optional<double> stop_price;
    std::string oca_group;
    // One entry order per arm, session and side, ever. Repeats, restarts and duplicate events
    // all map onto the same key, which the execution journal refuses to reuse.
    std::string client_key() const {
        return "mnq:" + arm + ":" + session + ":" + (side == Side::Buy ? "long" : "short") +
               (tag.empty() ? "" : ":" + tag);
    }
};

// A signal exists only once the trigger bar has been RECEIVED. Bars the backtest would have had
// but this feed had not delivered by `as_of` are excluded, so the decision time is the receipt
// instant, not the market label.
inline std::optional<Signal> signal_from_received(const std::vector<shadow::ObservedBar> &obs,
                                                  const arms::SessionInfo &s, const arms::ArmParams &p,
                                                  const std::string &arm, std::int64_t as_of) {
    std::vector<arms::Bar> bars;
    std::map<std::int64_t, std::int64_t> received_at;
    for (const auto &b : obs) {
        if (b.market_ts < s.open_ts || b.market_ts >= s.close_ts)
            continue;
        if (b.observed_utc > as_of)
            continue;
        bars.push_back({b.market_ts, b.open, b.high, b.low, b.close});
        received_at[b.market_ts] = b.observed_utc;
    }
    if (bars.empty())
        return std::nullopt;
    std::sort(bars.begin(), bars.end(), [](const auto &a, const auto &b) { return a.ts < b.ts; });
    const auto leg = arms::plan(bars, s, p);
    if (!leg.traded)
        return std::nullopt;
    const auto it = received_at.find(leg.entry_ts);
    if (it == received_at.end())
        return std::nullopt;
    // A breakout cannot be known until the entire range and every subsequent minute
    // through the chosen trigger are present. Otherwise a late bar can alter the
    // range or reveal an earlier breakout. Refuse ambiguous duplicates/contracts.
    std::int64_t knowable = it->second;
    if (p.breakout) {
        if (p.range_minutes <= 0 || p.range_start < 0)
            return std::nullopt;
        const auto first = s.open_ts + static_cast<std::int64_t>(p.range_start) * 60;
        if (leg.entry_ts < first || leg.entry_ts >= s.close_ts ||
            (leg.entry_ts - first) % 60 != 0)
            return std::nullopt;
        std::map<std::int64_t, const shadow::ObservedBar *> by_minute;
        std::string contract;
        for (const auto &b : obs) {
            if (b.observed_utc > as_of || b.market_ts < first || b.market_ts > leg.entry_ts)
                continue;
            if ((b.market_ts - first) % 60 != 0 || b.contract.empty() ||
                b.observed_utc < b.market_ts + 60 ||
                !by_minute.emplace(b.market_ts, &b).second)
                return std::nullopt;
            if (contract.empty()) contract = b.contract;
            if (contract != b.contract) return std::nullopt;
        }
        for (auto ts = first; ts <= leg.entry_ts; ts += 60) {
            const auto b = by_minute.find(ts);
            if (b == by_minute.end()) return std::nullopt;
            knowable = std::max(knowable, b->second->observed_utc);
        }
    }
    Signal sig;
    sig.arm = arm;
    sig.session = s.trade_date;
    sig.side = leg.is_long ? Side::Buy : Side::Sell;
    sig.decision_utc = knowable;
    sig.trigger_market_ts = leg.entry_ts;
    sig.level = leg.entry_ref;
    const auto trigger = std::find_if(obs.begin(), obs.end(), [&](const auto &b) {
        return b.market_ts == leg.entry_ts && b.observed_utc <= as_of;
    });
    sig.price_then = trigger == obs.end() ? leg.entry_ref : trigger->close;
    sig.note = "arm " + arm + " entry at the " + std::to_string(leg.entry_ref) + " level";
    return sig;
}

// ---------- gates ------------------------------------------------------------------------

struct Verdict {
    bool allowed{false};
    std::string reason;
};

inline std::string hhmm(const std::string &t) { return t; }

// America/Chicago offset in seconds (CST -6h, CDT -5h) by the US rule: second Sunday of March
// 02:00 local to first Sunday of November 02:00 local. No tz database dependency.
inline int chicago_offset_s(std::int64_t utc) {
    const std::time_t t = static_cast<std::time_t>(utc);
    std::tm g{};
    gmtime_r(&t, &g);
    const int year = g.tm_year + 1900;
    const auto nth_sunday = [year](int month, int n) {
        std::tm first{};
        first.tm_year = year - 1900;
        first.tm_mon = month;
        first.tm_mday = 1;
        std::time_t tt = timegm(&first);
        std::tm f{};
        gmtime_r(&tt, &f);
        return 1 + ((7 - f.tm_wday) % 7) + (n - 1) * 7;
    };
    std::tm start{};
    start.tm_year = year - 1900;
    start.tm_mon = 2;
    start.tm_mday = nth_sunday(2, 2);
    start.tm_hour = 8; // 02:00 CST
    std::tm end{};
    end.tm_year = year - 1900;
    end.tm_mon = 10;
    end.tm_mday = nth_sunday(10, 1);
    end.tm_hour = 7; // 02:00 CDT
    const std::time_t a = timegm(&start), b = timegm(&end);
    return (t >= a && t < b) ? -5 * 3600 : -6 * 3600;
}

// UTC instant of an exchange-local date/time ("YYYY-MM-DD", "HH:MM" in America/Chicago).
inline std::int64_t utc_from_ct(const std::string &date, const std::string &time) {
    std::tm d{};
    d.tm_year = std::stoi(date.substr(0, 4)) - 1900;
    d.tm_mon = std::stoi(date.substr(5, 2)) - 1;
    d.tm_mday = std::stoi(date.substr(8, 2));
    d.tm_hour = std::stoi(time.substr(0, 2));
    d.tm_min = std::stoi(time.substr(3, 2));
    const std::int64_t local = timegm(&d);
    return local - chicago_offset_s(local); // offset resolved at the local instant
}

inline bool in_window(const TrialConfig &c, std::int64_t now_utc) {
    // HH:MM window compared as minutes of the day, in exchange time when configured.
    const auto f = [](const std::string &t) {
        try {
            return std::stoi(t.substr(0, 2)) * 60 + std::stoi(t.substr(3, 2));
        } catch (...) {
            return -1;
        }
    };
    const int lo = f(c.use_exchange_time ? c.window_start_ct : c.window_start_utc);
    const int hi = f(c.use_exchange_time ? c.window_end_ct : c.window_end_utc);
    if (lo < 0 || hi < 0 || hi <= lo)
        return false; // an unreadable window fails closed
    const std::int64_t local = c.use_exchange_time ? now_utc + chicago_offset_s(now_utc) : now_utc;
    const std::int64_t day = ((local % 86400) + 86400) % 86400;
    const int m = static_cast<int>(day / 60);
    return m >= lo && m <= hi;
}

// The window must be readable; whether it is open now is a separate question.
inline bool window_readable(const TrialConfig &c) {
    const auto f = [](const std::string &t) {
        try {
            return std::stoi(t.substr(0, 2)) * 60 + std::stoi(t.substr(3, 2));
        } catch (...) {
            return -1;
        }
    };
    const int lo = f(c.use_exchange_time ? c.window_start_ct : c.window_start_utc);
    const int hi = f(c.use_exchange_time ? c.window_end_ct : c.window_end_utc);
    return lo >= 0 && hi > lo && hi < 1440 + 1;
}

// Limits the operator must have set before anything can be armed. A zero is "not authorised",
// not "no limit".
inline Verdict limits_configured(const TrialConfig &c) {
    if (c.quantity <= 0 || c.max_position_contracts <= 0)
        return {false, "quantity/max_position_contracts not configured"};
    if (c.max_order_notional <= 0)
        return {false, "max_order_notional not configured"};
    if (c.max_daily_loss <= 0)
        return {false, "max_daily_loss not configured"};
    if (c.stale_cutoff_s <= 0)
        return {false, "stale_cutoff_s not configured"};
    if (c.con_id <= 0)
        return {false, "contract con_id not configured"};
    if (!window_readable(c))
        return {false, "trading window not readable"};
    return {true, ""};
}

// Environment evidence: the broker must be ready, the account must be the configured DU paper
// account, and the gateway must have reported that account in managedAccounts. A port number
// is not evidence of anything.
struct EnvEvidence {
    std::string account;
    bool broker_ready{false};
    bool managed_account_match{false};
};

inline Verdict check_environment(const TrialConfig &c, const EnvEvidence &ev) {
    if (ev.account.empty())
        return {false, "no account configured"};
    if (!ev.account.starts_with("DU"))
        return {false, "account is not a DU paper account"};
    if (c.allowed_accounts.empty())
        return {false, "paper allowlist is empty"};
    for (const auto &a : c.allowed_accounts)
        if (!a.starts_with("DU"))
            return {false, "allowlist contains a non-paper account id"};
    if (std::find(c.allowed_accounts.begin(), c.allowed_accounts.end(), ev.account) == c.allowed_accounts.end())
        return {false, "account is not in the paper allowlist"};
    if (!ev.broker_ready)
        return {false, "broker not ready"};
    if (!ev.managed_account_match)
        return {false, "gateway did not report the configured account in managedAccounts"};
    return {true, ""};
}

// ---------- trader -----------------------------------------------------------------------

// The only object that can reach Broker::submit. Disarmed unless every gate passes.
class PaperTrader {
  public:
    PaperTrader(Broker &broker, EventJournal &journal, ExecLimits exec, TrialConfig cfg,
                std::string account, std::string audit_path)
        : broker_(broker), journal_(journal), exec_(exec), cfg_(std::move(cfg)),
          account_(std::move(account)), audit_path_(std::move(audit_path)),
          engine_(broker, journal, trial_policy(exec), account_, cfg_.kill_file) {}

    // The trial policy: a position is never reversed, and a fill that would is booked and
    // flagged instead of silently accepted.
    static ExecLimits trial_policy(ExecLimits l) {
        l.disallow_position_reversal = true;
        return l;
    }

    void open() { engine_.open(); }
    ExecutionEngine &engine() { return engine_; }
    const TrialConfig &config() const { return cfg_; }
    bool armed() const { return cfg_.armed; }
    std::int64_t submit_calls() const { return submit_calls_; }
    bool broker_ready() const { return broker_.ready(); }
    bool broker_read_only() const { return broker_.read_only(); }
    double position() const { return engine_.position(1); }
    bool kill_switch_on() const { return kill_switch_active(cfg_.kill_file); }

    // Full decision and risk path, audit record written, no broker call. Returns the same
    // ExecCheck the armed path would use, so the preview cannot disagree with submission.
    ExecCheck dry_run(const Signal &sig, const PriceMark &mark, std::int64_t now_s, std::string &why) {
        const EnvEvidence ev{account_, broker_.ready(), env_managed_ok_};
        const Verdict env = check_environment(cfg_, ev);
        const Verdict lim = limits_configured(cfg_);
        Order intent = order_for(sig, mark, cfg_.quantity);
        ExecCheck chk = engine_.check(intent, mark, now_s);
        why.clear();
        if (!cfg_.armed)
            why = "disarmed";
        else if (!env.allowed)
            why = env.reason;
        else if (!lim.allowed)
            why = lim.reason;
        else if (kill_switch_active(cfg_.kill_file))
            why = "kill switch engaged";
        else if (!in_window(cfg_, now_s))
            why = "outside the trading window";
        else if (!chk.allowed)
            why = chk.reason;
        audit("DRY_RUN_INTENT", sig, mark, now_s, chk.allowed, why.empty() ? "would submit" : why);
        return chk;
    }

    // Armed submission. Refuses on any failed gate; never retries; one order per client_key.
    ExecResult submit(const Signal &sig, const PriceMark &mark, std::int64_t now_s, std::string &why) {
        return submit_qty(sig, cfg_.quantity, mark, now_s, why, false);
    }

    // Position-reducing submissions (exits, flatten) are exempt from the entry window and the
    // kill switch: a switch that trapped a position would be the opposite of a safety control.
    // They are NOT exempt from the arming flag, the environment check, the configured limits or
    // price freshness, and the quantity may never exceed the open position.
    ExecResult submit_reduce(const Signal &sig, double qty, const PriceMark &mark, std::int64_t now_s,
                             std::string &why) {
        const double pos = engine_.position(1);
        const bool same_side = (sig.side == Side::Sell && pos > 0) || (sig.side == Side::Buy && pos < 0);
        if (std::abs(pos) < 1e-9 || !same_side) {
            why = "no position to reduce";
            audit("EXIT_REFUSED", sig, mark, now_s, false, why);
            return ExecResult::Blocked;
        }
        if (qty > std::abs(pos) + 1e-9) {
            why = "reduce quantity exceeds the open position";
            audit("EXIT_REFUSED", sig, mark, now_s, false, why);
            return ExecResult::Blocked;
        }
        return submit_qty(sig, qty, mark, now_s, why, true);
    }

    ExecResult submit_qty(const Signal &sig, double qty, const PriceMark &mark, std::int64_t now_s,
                          std::string &why, bool reduce_only) {
        why.clear();
        const EnvEvidence ev{account_, broker_.ready(), env_managed_ok_};
        const Verdict env = check_environment(cfg_, ev);
        const Verdict lim = limits_configured(cfg_);
        if (!cfg_.armed) { why = "disarmed"; return refuse(sig, mark, now_s, why); }
        if (broker_.read_only()) { why = "broker is read-only"; return refuse(sig, mark, now_s, why); }
        if (!env.allowed) { why = env.reason; return refuse(sig, mark, now_s, why); }
        if (!lim.allowed) { why = lim.reason; return refuse(sig, mark, now_s, why); }
        if (!reduce_only && kill_switch_active(cfg_.kill_file)) { why = "kill switch engaged"; return refuse(sig, mark, now_s, why); }
        if (!reduce_only && !in_window(cfg_, now_s)) { why = "outside the trading window"; return refuse(sig, mark, now_s, why); }
        Order intent = order_for(sig, mark, qty);
        intent.reduce_only = reduce_only;
        ++submit_calls_;
        const ExecResult r = engine_.submit(intent, mark, now_s);
        audit(r == ExecResult::Submitted ? "SUBMIT" : (r == ExecResult::Duplicate ? "DUPLICATE" : "BLOCKED"),
              sig, mark, now_s, r == ExecResult::Submitted, engine_.block_reason());
        if (r != ExecResult::Submitted)
            why = engine_.block_reason().empty() ? "duplicate client key" : engine_.block_reason();
        return r;
    }

    // Called only after the broker reported the configured paper account in managedAccounts.
    void set_managed_account_verified(bool ok) { env_managed_ok_ = ok; }

  private:
    Order order_for(const Signal &sig, const PriceMark &mark, double qty) const {
        Order o;
        o.client_key = sig.client_key();
        o.ticker = 1;
        o.side = sig.side;
        o.type = sig.type;
        if (sig.limit_price)
            o.limit_price = sig.limit_price;
        if (sig.stop_price)
            o.stop_price = sig.stop_price;
        o.oca_group = sig.oca_group;
        o.quantity = qty;
        o.created_at = "";
        o.multiplier = cfg_.multiplier;
        (void)mark;
        return o;
    }

    ExecResult refuse(const Signal &sig, const PriceMark &mark, std::int64_t now_s, const std::string &why) {
        audit("REFUSED", sig, mark, now_s, false, why);
        return ExecResult::Blocked;
    }

    void audit(const std::string &kind, const Signal &sig, const PriceMark &mark, std::int64_t now_s,
               bool allowed, const std::string &reason) {
        if (audit_path_.empty())
            return;
        std::ofstream f(audit_path_, std::ios::app);
        f << "{\"event\":\"" << kind << "\",\"utc\":" << now_s
          << ",\"account\":\"" << mask_account(account_) << "\",\"arm\":\"" << sig.arm
          << "\",\"session\":\"" << sig.session << "\",\"client_key\":\"" << sig.client_key()
          << "\",\"side\":\"" << (sig.side == Side::Buy ? "long" : "short") << "\",\"quantity\":" << cfg_.quantity
          << ",\"decision_utc\":" << sig.decision_utc << ",\"price\":" << mark.price
          << ",\"price_source\":\"" << to_string(mark.source) << "\",\"price_ts\":" << mark.as_of_s
          << ",\"allowed\":" << (allowed ? "true" : "false") << ",\"reason\":\"" << reason << "\"}\n";
    }

    Broker &broker_;
    EventJournal &journal_;
    ExecLimits exec_;
    TrialConfig cfg_;
    std::string account_;
    std::string audit_path_;
    ExecutionEngine engine_;
    bool env_managed_ok_{false};
    std::int64_t submit_calls_{0};
};

} // namespace algo::paper

