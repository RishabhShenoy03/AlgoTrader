#include "PropFirm.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>

namespace algo::prop {
namespace {

std::string trim(const std::string &s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos)
        return {};
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

bool parse_bool(const std::string &v) {
    if (v == "yes" || v == "true" || v == "1")
        return true;
    if (v == "no" || v == "false" || v == "0")
        return false;
    throw std::invalid_argument("not a boolean: " + v);
}

std::string clean(const std::string &s) {
    std::string out = s;
    std::replace(out.begin(), out.end(), ',', ';');
    std::replace(out.begin(), out.end(), '\n', ' ');
    return out;
}

} // namespace

std::string to_string(MllMode mode) {
    switch (mode) {
    case MllMode::TrailingEod: return "trailing_eod";
    case MllMode::TrailingIntraday: return "trailing_intraday";
    case MllMode::Static: return "static";
    }
    return "unknown";
}

std::string to_string(ConsistencyMode mode) {
    switch (mode) {
    case ConsistencyMode::Off: return "off";
    case ConsistencyMode::PercentOfProfitTarget: return "percent_of_profit_target";
    case ConsistencyMode::PercentOfTotalProfit: return "percent_of_total_profit";
    }
    return "unknown";
}

Rules load_rules(const std::string &path) {
    std::ifstream in(path);
    if (!in)
        throw std::runtime_error("cannot read rules file: " + path);
    Rules r;
    std::string line;
    int n = 0;
    while (std::getline(in, line)) {
        ++n;
        const auto hash = line.find('#');
        if (hash != std::string::npos)
            line = line.substr(0, hash);
        line = trim(line);
        if (line.empty())
            continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos)
            throw std::runtime_error(path + ":" + std::to_string(n) + ": expected key = value");
        const auto key = trim(line.substr(0, eq));
        const auto value = trim(line.substr(eq + 1));
        auto number = [&]() { return std::stod(value); };
        if (key == "name") r.name = value;
        else if (key == "version") r.version = value;
        else if (key == "source") r.source = value;
        else if (key == "starting_balance") r.starting_balance = number();
        else if (key == "profit_target") r.profit_target = number();
        else if (key == "max_loss_limit") r.max_loss_limit = number();
        else if (key == "mll_mode") {
            if (value == "trailing_eod") r.mll_mode = MllMode::TrailingEod;
            else if (value == "trailing_intraday") r.mll_mode = MllMode::TrailingIntraday;
            else if (value == "static") r.mll_mode = MllMode::Static;
            else throw std::runtime_error("unknown mll_mode: " + value);
        } else if (key == "mll_locks_at_start_balance") r.mll_locks_at_start_balance = parse_bool(value);
        else if (key == "unrealized_counts") r.unrealized_counts = parse_bool(value);
        else if (key == "consistency") {
            if (value == "off") r.consistency = ConsistencyMode::Off;
            else if (value == "percent_of_profit_target") r.consistency = ConsistencyMode::PercentOfProfitTarget;
            else if (value == "percent_of_total_profit") r.consistency = ConsistencyMode::PercentOfTotalProfit;
            else throw std::runtime_error("unknown consistency mode: " + value);
        } else if (key == "consistency_threshold") r.consistency_threshold = number();
        else if (key == "min_trading_days") r.min_trading_days = std::stoi(value);
        else if (key == "max_contracts_mini") r.max_contracts_mini = std::stoi(value);
        else if (key == "micro_per_mini") r.micro_per_mini = std::stoi(value);
        else if (key == "instrument_is_micro") r.instrument_is_micro = parse_bool(value);
        else if (key == "daily_loss_limit") r.daily_loss_limit = number();
        else if (key == "session_utc_offset_minutes") r.session_utc_offset_minutes = std::stoi(value);
        else if (key == "session_open_minute") r.session_open_minute = std::stoi(value);
        else if (key == "session_close_minute") r.session_close_minute = std::stoi(value);
        else if (key == "no_new_after_minute") r.no_new_after_minute = std::stoi(value);
        else if (key == "flatten_at_close") r.flatten_at_close = parse_bool(value);
        else if (key == "stop_at_verdict") r.stop_at_verdict = parse_bool(value);
        else if (key == "commission_per_contract_side") r.commission_per_contract_side = number();
        else if (key == "exchange_fee_per_contract_side") r.exchange_fee_per_contract_side = number();
        else if (key == "slippage_ticks") r.slippage_ticks = number();
        else if (key == "tick_size") r.tick_size = number();
        else if (key == "tick_value") r.tick_value = number();
        else if (key == "funded_payout_cap") r.funded_payout_cap = number();
        else if (key == "funded_winning_days_required") r.funded_winning_days_required = std::stoi(value);
        else if (key == "funded_min_winning_day") r.funded_min_winning_day = number();
        else if (key == "funded_split") r.funded_split = number();
        else throw std::runtime_error(path + ":" + std::to_string(n) + ": unknown key " + key);
    }
    if (!(r.starting_balance > 0) || !(r.max_loss_limit > 0) || !(r.tick_size > 0) || !(r.tick_value > 0))
        throw std::runtime_error("rules need positive starting_balance, max_loss_limit, tick_size, tick_value");
    if (r.max_loss_limit >= r.starting_balance)
        throw std::runtime_error("max_loss_limit must be smaller than starting_balance");
    return r;
}

Simulator::Simulator(Rules rules, std::int64_t start_ts)
    : rules_(std::move(rules)), day_(day_key(start_ts)), balance_(rules_.starting_balance),
      peak_eod_(rules_.starting_balance), mll_(rules_.starting_balance - rules_.max_loss_limit),
      day_start_balance_(rules_.starting_balance) {
    log(start_ts, "note", "start balance=" + std::to_string(balance_) + " mll=" + std::to_string(mll_) +
                              " mode=" + to_string(rules_.mll_mode));
}

int Simulator::local_minute(std::int64_t ts) const {
    // Minutes since the local epoch, then folded into a day. The offset is configuration:
    // DST is the caller's business, and is called out in the docs rather than guessed.
    const std::int64_t local = ts + static_cast<std::int64_t>(rules_.session_utc_offset_minutes) * 60;
    std::int64_t m = local / 60;
    m %= 1440;
    if (m < 0)
        m += 1440;
    return static_cast<int>(m);
}

std::int64_t Simulator::day_key(std::int64_t ts) const {
    const std::int64_t local = ts + static_cast<std::int64_t>(rules_.session_utc_offset_minutes) * 60;
    const std::int64_t shifted = local - static_cast<std::int64_t>(rules_.session_open_minute) * 60;
    std::int64_t d = shifted / 86400;
    if (shifted < 0 && shifted % 86400 != 0)
        --d;
    return d;
}

void Simulator::log(std::int64_t ts, const std::string &kind, const std::string &detail) {
    events_.push_back({ts, kind, clean(detail), status().equity});
}

bool Simulator::can_trade(std::int64_t ts) const {
    if ((failed_ && rules_.stop_at_verdict) || (passed_ && rules_.stop_at_verdict) || day_locked_)
        return false;
    const int m = local_minute(ts);
    const bool in_session = m >= rules_.session_open_minute || m < rules_.session_close_minute;
    const bool entry_ok = m >= rules_.session_open_minute || m < rules_.no_new_after_minute;
    return in_session && entry_ok;
}

int Simulator::contracts_remaining() const {
    const int cap = rules_.instrument_is_micro ? rules_.max_contracts_mini * rules_.micro_per_mini
                                               : rules_.max_contracts_mini;
    return std::max(0, cap - std::abs(position_));
}

double Simulator::effective_target() const {
    double target = rules_.profit_target;
    if (rules_.consistency == ConsistencyMode::PercentOfProfitTarget && rules_.consistency_threshold > 0 &&
        best_day_ > 0)
        target = std::max(target, best_day_ / rules_.consistency_threshold);
    return target;
}

Status Simulator::status() const {
    Status s;
    s.balance = balance_;
    s.realised = realised_;
    s.position = position_;
    s.mll = mll_;
    s.peak_eod_balance = peak_eod_;
    s.best_day = best_day_;
    s.today_pnl = balance_ - day_start_balance_;
    s.trading_days = trading_days_;
    s.passed = passed_;
    s.failed = failed_;
    s.day_locked = day_locked_;
    s.verdict = verdict_;
    const double mark = last_price_ > 0 ? last_price_ : avg_price_;
    s.unrealised = position_ * (mark - avg_price_) * multiplier();
    s.equity = balance_ + s.unrealised;
    return s;
}

void Simulator::flatten(std::int64_t ts, double price, const std::string &why) {
    if (position_ == 0)
        return;
    const int qty = std::abs(position_);
    const double pnl = (price - avg_price_) * static_cast<double>(position_) * multiplier();
    const double fee = qty * fee_per_contract();
    balance_ += pnl - fee;
    realised_ += pnl - fee;
    position_ = 0;
    avg_price_ = 0.0;
    events_.push_back({ts, "flatten", why + " @ " + std::to_string(price), balance_});
}

void Simulator::enforce_close(std::int64_t ts) {
    if (!rules_.flatten_at_close || position_ == 0)
        return;
    const int m = local_minute(ts);
    // Session ended but the trading day (17:00 local) has not rolled yet.
    if (m >= rules_.session_close_minute && m < rules_.session_open_minute)
        flatten(ts, last_price_ > 0 ? last_price_ : avg_price_, "session close");
}

void Simulator::end_day(std::int64_t ts) {
    if (day_ended_)
        return;
    day_ended_ = true;
    if (rules_.flatten_at_close && position_ != 0)
        flatten(ts, last_price_ > 0 ? last_price_ : avg_price_, "forced flat at session close");
    const double day_pnl = balance_ - day_start_balance_;
    if (rules_.daily_loss_limit > 0 && day_pnl <= -rules_.daily_loss_limit) {
        day_locked_ = true;
        events_.push_back({ts, "note", "daily loss limit reached: flat, no new entries until next session",
                           balance_});
    }
    if (day_pnl != 0.0 || position_ != 0)
        ++trading_days_;
    best_day_ = std::max(best_day_, day_pnl);
    peak_eod_ = std::max(peak_eod_, balance_);
    if (rules_.mll_mode == MllMode::TrailingEod) {
        double candidate = balance_ - rules_.max_loss_limit;
        if (rules_.mll_locks_at_start_balance)
            candidate = std::min(candidate, rules_.starting_balance);
        if (candidate > mll_) {
            mll_ = candidate;
            events_.push_back({ts, "threshold", "end-of-day trail: mll=" + std::to_string(mll_), balance_});
        }
    }
    events_.push_back({ts, "day", "close balance=" + std::to_string(balance_) + " pnl=" +
                                      std::to_string(day_pnl) + " mll=" + std::to_string(mll_),
                       balance_});
    try_pass(ts);
}

void Simulator::roll(std::int64_t ts) {
    enforce_close(ts);
    const auto k = day_key(ts);
    if (k == day_)
        return;
    end_day(ts);
    day_ = k;
    day_ended_ = false;
    day_start_balance_ = balance_;
    day_locked_ = false;
}

void Simulator::finish(std::int64_t ts) {
    roll(ts);
    end_day(ts);
}

void Simulator::try_pass(std::int64_t ts) {
    if (failed_ || passed_)
        return;
    const double total = balance_ - rules_.starting_balance;
    if (total + 1e-9 < effective_target())
        return;
    if (trading_days_ < rules_.min_trading_days)
        return;
    if (rules_.consistency == ConsistencyMode::PercentOfTotalProfit && total > 0 &&
        best_day_ > rules_.consistency_threshold * total)
        return;
    passed_ = true;
    verdict_ = "evaluation passed (funded phase is separate and not a payout)";
    events_.push_back({ts, "pass",
                       "target=" + std::to_string(effective_target()) + " balance=" +
                           std::to_string(balance_) + " days=" + std::to_string(trading_days_),
                       balance_});
}

void Simulator::check_breach(std::int64_t ts, double price) {
    if (passed_ || breach_recorded_)
        return;
    if (failed_ && rules_.stop_at_verdict)
        return;
    const double unrealised = position_ * (price - avg_price_) * multiplier();
    const double equity = rules_.unrealized_counts ? balance_ + unrealised : balance_;
    if (equity > mll_ + 1e-9)
        return;
    failed_ = true;
    breach_recorded_ = true;
    verdict_ = "maximum loss limit breached";
    events_.push_back({ts, "breach", "equity=" + std::to_string(equity) + " mll=" + std::to_string(mll_) +
                                         " at " + std::to_string(price),
                       equity});
    // Research mode records the breach and keeps the strategy's own exits: the liquidation is
    // hypothetical, so the trade list stays the strategy's and not the firm's.
    if (!rules_.stop_at_verdict) {
        events_.push_back({ts, "note", "hypothetical breach: no liquidation in research mode", equity});
        return;
    }
    flatten(ts, price, "forced liquidation on breach");
    events_.push_back({ts, "fail", "maximum loss limit", balance_});
}

void Simulator::fill(std::int64_t ts, bool buy, int contracts, double price) {
    roll(ts);
    if (contracts <= 0 || price <= 0) {
        log(ts, "reject", "invalid fill");
        return;
    }
    if ((failed_ && rules_.stop_at_verdict) || (passed_ && rules_.stop_at_verdict)) {
        log(ts, "reject", "account is closed for evaluation: " + verdict_);
        return;
    }
    const int projected = position_ + (buy ? contracts : -contracts);
    // The session cutoff and the daily lock block NEW exposure only. Reducing or closing a
    // position must always be possible, otherwise the last minutes of a session become
    // un-exitable and a flatten has to be faked at the session boundary.
    const bool reducing = position_ != 0 && std::abs(projected) < std::abs(position_);
    if (!reducing && !can_trade(ts)) {
        log(ts, "reject", day_locked_ ? "daily loss lock" : "outside the allowed entry window");
        return;
    }
    const int cap = rules_.instrument_is_micro ? rules_.max_contracts_mini * rules_.micro_per_mini
                                               : rules_.max_contracts_mini;
    if (std::abs(projected) > cap) {
        log(ts, "reject", "contract limit " + std::to_string(cap));
        return;
    }
    const double fee = contracts * fee_per_contract();
    balance_ -= fee;
    realised_ -= fee;
    if (position_ == 0) {
        position_ = buy ? contracts : -contracts;
        avg_price_ = price;
    } else if ((position_ > 0) == buy) {
        const double total = std::abs(position_) + contracts;
        avg_price_ = (avg_price_ * std::abs(position_) + price * contracts) / total;
        position_ = buy ? static_cast<int>(total) : -static_cast<int>(total);
    } else {
        const int closing = std::min(std::abs(position_), contracts);
        const double pnl = (price - avg_price_) * closing * (position_ > 0 ? 1.0 : -1.0) * multiplier();
        balance_ += pnl;
        realised_ += pnl;
        position_ += buy ? closing : -closing;
        if (position_ == 0)
            avg_price_ = 0.0;
        if (contracts > closing) {
            position_ = buy ? (contracts - closing) : -(contracts - closing);
            avg_price_ = price;
        }
    }
    last_price_ = price;
    log(ts, "fill", std::string(buy ? "buy " : "sell ") + std::to_string(contracts) + " @ " +
                        std::to_string(price) + " fee=" + std::to_string(fee));
    check_breach(ts, price);
}

void Simulator::mark(std::int64_t ts, double price) {
    roll(ts);
    if (position_ != 0)
        check_breach(ts, price);
    if (rules_.mll_mode == MllMode::TrailingIntraday && !failed_ && !passed_) {
        double candidate = balance_ + position_ * (price - avg_price_) * multiplier() -
                           rules_.max_loss_limit;
        if (rules_.mll_locks_at_start_balance)
            candidate = std::min(candidate, rules_.starting_balance);
        if (candidate > mll_) {
            mll_ = candidate;
            events_.push_back({ts, "threshold", "intraday trail: mll=" + std::to_string(mll_), balance_});
        }
    }
    last_price_ = price;
    if (rules_.daily_loss_limit > 0 && !failed_) {
        const double day_pnl = balance_ + position_ * (price - avg_price_) * multiplier() -
                               day_start_balance_;
        if (day_pnl <= -rules_.daily_loss_limit && !day_locked_) {
            day_locked_ = true;
            flatten(ts, price, "daily loss limit");
            events_.push_back({ts, "note", "daily loss lock until next session", balance_});
        }
    }
}

void Simulator::extremes(std::int64_t ts, double high, double low) {
    roll(ts);
    if (position_ == 0 || failed_ || passed_)
        return;
    // Bar-based data cannot say whether the high or the low printed first. The conservative
    // convention is documented and applied here: assume the adverse extreme came first.
    const double worst = position_ > 0 ? low : high;
    check_breach(ts, worst);
}

FundedAccount::FundedAccount(FundedRules rules, double starting_balance)
    : rules_(std::move(rules)), balance_(starting_balance) {}

void FundedAccount::on_day(double net_pnl) {
    balance_ += net_pnl;
    if (net_pnl >= rules_.min_winning_day)
        ++winning_days_;
}

FundedStatus FundedAccount::status() const {
    FundedStatus s;
    s.balance = balance_;
    s.winning_days = winning_days_;
    s.payout_eligible = winning_days_ >= rules_.winning_days_required;
    if (s.payout_eligible && balance_ > 0) {
        s.max_payout = std::min(0.5 * balance_, rules_.payout_cap);
        s.trader_share = s.max_payout * rules_.profit_split;
    }
    return s;
}

} // namespace algo::prop
