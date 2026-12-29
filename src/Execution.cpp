#include "Execution.hpp"
#include <algorithm>
#include <set>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace algo {
namespace {

const char *status_name(ExecStatus s) {
    switch (s) {
    case ExecStatus::Intent: return "intent";
    case ExecStatus::Submitting: return "submitting";
    case ExecStatus::Acknowledged: return "acknowledged";
    case ExecStatus::PartiallyFilled: return "partially_filled";
    case ExecStatus::Filled: return "filled";
    case ExecStatus::CancelPending: return "cancel_pending";
    case ExecStatus::Cancelled: return "cancelled";
    case ExecStatus::Rejected: return "rejected";
    case ExecStatus::Quarantined: return "quarantined";
    }
    return "unknown";
}

ExecStatus status_from_int(int v) {
    if (v < 0 || v > static_cast<int>(ExecStatus::Quarantined))
        throw std::runtime_error("invalid execution status in journal");
    return static_cast<ExecStatus>(v);
}

bool working(ExecStatus s) {
    return s == ExecStatus::Intent || s == ExecStatus::Submitting || s == ExecStatus::Acknowledged ||
           s == ExecStatus::PartiallyFilled || s == ExecStatus::CancelPending;
}

// Journal payload fields are '|' separated; free text must not smuggle a separator.
std::string clean(std::string text) {
    for (char &c : text)
        if (c == '|' || c == '\n' || c == '\r')
            c = '/';
    return text;
}

std::vector<std::string> split(const std::string &payload) {
    std::vector<std::string> out;
    std::istringstream in(payload);
    std::string field;
    while (std::getline(in, field, '|'))
        out.push_back(field);
    return out;
}

double number(const std::string &field, const char *what) {
    std::size_t used{};
    double v = std::stod(field, &used);
    if (used != field.size() || !std::isfinite(v))
        throw std::runtime_error(std::string("invalid ") + what + " in journal");
    return v;
}

long broker_id(const std::string &field) {
    std::size_t used{};
    const long v = std::stol(field, &used);
    if (used != field.size() || v < 0)
        throw std::runtime_error("invalid broker order id in journal");
    return v;
}

} // namespace

std::string to_string(ExecStatus s) { return status_name(s); }

std::string to_string(ExecResult r) {
    switch (r) {
    case ExecResult::Submitted: return "submitted";
    case ExecResult::Duplicate: return "duplicate";
    case ExecResult::Blocked: return "blocked";
    case ExecResult::Failed: return "failed";
    }
    return "unknown";
}

bool is_terminal(ExecStatus s) {
    return s == ExecStatus::Filled || s == ExecStatus::Cancelled || s == ExecStatus::Rejected;
}

std::string trading_day_key(std::int64_t utc_s) {
    using namespace std::chrono;
    // Located once: the tz database is read-only and thread-safe after load.
    static const time_zone *zone = [] () -> const time_zone * {
        try {
            return locate_zone("America/New_York");
        } catch (const std::exception &) {
            return nullptr;
        }
    }();
    if (!zone)
        throw std::runtime_error("timezone database unavailable: cannot define the trading day");
    const auto local = zone->to_local(sys_seconds{seconds{utc_s}});
    auto day = floor<days>(local);
    // CME trade date: the session opening at 18:00 ET is booked to the *next* calendar day,
    // which is the date the exchange and the broker's statements use. An instant at 12:38 ET
    // Monday therefore belongs to trade date Monday (its session opened Sunday evening), and
    // only the 18:00 ET instant moves the counter. Anything before 18:00 keeps the current
    // local date.
    year_month_day ymd{day};
    if (local - day >= hours(18))
        ymd = year_month_day{local_days{ymd} + days{1}};
    char buffer[16];
    std::snprintf(buffer, sizeof buffer, "%04d-%02u-%02u", static_cast<int>(ymd.year()),
                  static_cast<unsigned>(ymd.month()), static_cast<unsigned>(ymd.day()));
    return buffer;
}

std::string append_alert(const std::string &journal_path, std::int64_t now_s,
                         const std::string &masked_account, const std::string &client_key,
                         const std::string &status, double filled, const std::string &halt_reason) {
    std::filesystem::path alert{journal_path};
    alert.replace_extension(".alert");
    std::ofstream out(alert, std::ios::app);
    if (!out)
        throw std::runtime_error("cannot open alert file " + alert.string());
    out << "ALERT " << now_s << " account=" << masked_account << " key=" << client_key
        << " status=" << status << " filled=" << filled << " halt='" << clean(halt_reason) << "'\n";
    return alert.string();
}

void require_paper_account(const std::string &account, const std::vector<std::string> &allowed) {
    if (account.empty())
        throw std::invalid_argument("paper execution requires an explicit account id");
    if (!account.starts_with("DU"))
        throw std::invalid_argument("refusing non-paper account '" + account +
                                    "': paper execution requires a DU paper account");
    if (allowed.empty())
        throw std::invalid_argument("paper account allowlist is empty; refusing to trade on '" +
                                    account + "'");
    if (std::find(allowed.begin(), allowed.end(), account) == allowed.end())
        throw std::invalid_argument("account '" + account + "' is not in the paper allowlist");
    for (const auto &entry : allowed)
        if (!entry.starts_with("DU"))
            throw std::invalid_argument("allowlist entry '" + entry +
                                        "' is not a paper account; live ids are never accepted");
}

ExecutionEngine::ExecutionEngine(Broker &broker, EventJournal &journal, ExecLimits limits,
                                 std::string account, std::string kill_file)
    : broker_(broker), journal_(journal), limits_(std::move(limits)), account_(std::move(account)),
      kill_file_(std::move(kill_file)),
      clock_([] { return static_cast<std::int64_t>(std::time(nullptr)); }) {
    require_paper_account(account_, limits_.allowed_accounts);
    if (!std::isfinite(limits_.max_order_notional) || limits_.max_order_notional <= 0 ||
        limits_.max_outstanding_orders < 0 || limits_.ack_timeout_s <= 0 ||
        limits_.cancel_timeout_s <= 0 || !std::isfinite(limits_.max_daily_realized_loss) ||
        limits_.max_daily_realized_loss < 0)
        throw std::invalid_argument("invalid execution limits");
}

void ExecutionEngine::set_risk_gate(RiskGate gate) { gate_ = std::move(gate); }

void ExecutionEngine::set_clock(Clock clock) { clock_ = std::move(clock); }

void ExecutionEngine::open() {
    journal_.open();
    replay();
    if (!kill_file_.empty() && std::filesystem::exists(kill_file_)) {
        halted_ = true;
        halt_reason_ = "kill switch file present: " + kill_file_;
    }
    // The engine is the sole consumer of broker callbacks in this pipeline: status,
    // fills and commissions are journaled before they are applied.
    BrokerCallbacks c;
    c.on_order = [this](const OrderUpdate &u) { on_update(u, clock_()); };
    c.on_fill = [this](const Fill &f) { on_fill(f, clock_()); };
    c.on_commission = [this](const Commission &m) { on_commission(m); };
    c.on_snapshot = [this](const BrokerSnapshot &s) {
        try {
            reconcile(s, clock_());
        } catch (const std::exception &e) {
            // Keep the classified reason reconcile() already set (it names the ticker and
            // the quantities) instead of replacing it with the generic exception text.
            if (halt_reason_.empty() || halt_reason_ == "not reconciled")
                fail_closed(std::string("snapshot reconciliation failed: ") + e.what());
            else
                fail_closed(halt_reason_ + "; " + e.what());
        }
    };
    c.on_error = [this](const std::string &e) { fail_closed(e); };
    broker_.set_callbacks(std::move(c));
    opened_ = true;
}

void ExecutionEngine::replay() {
    std::map<std::string, double> booked; // client_key -> quantity from fill records
    for (const auto &r : journal_.replay()) {
        const auto f = split(r.payload);
        if (r.type == "exec_intent") {
            if (f.size() != 9 && f.size() != 10 && f.size() != 11 && f.size() != 12)
                throw std::runtime_error("malformed intent record");
            ExecOrder o;
            o.client_key = f[0];
            o.order.ticker = std::stoull(f[1]);
            o.order.side = f[2] == "buy" ? Side::Buy : Side::Sell;
            o.order.type = f[3] == "limit"   ? OrderType::Limit
                           : f[3] == "stop"  ? OrderType::Stop
                                             : OrderType::Market;
            o.order.quantity = number(f[4], "quantity");
            const double limit = number(f[5], "limit");
            if (limit > 0)
                o.order.limit_price = limit;
            o.order.multiplier = number(f[6], "multiplier");
            o.created_s = static_cast<std::int64_t>(number(f[7], "timestamp"));
            o.order.id = static_cast<OrderId>(number(f[8], "local order id"));
            if (f.size() >= 10 && f[9] == "1")
                o.order.reduce_only = true;
            if (f.size() >= 11) {
                const double sp = number(f[10], "stop price");
                if (sp > 0)
                    o.order.stop_price = sp;
            }
            if (f.size() == 12 && !f[11].empty())
                o.order.oca_group = f[11];
            o.updated_s = o.created_s;
            o.order.client_key = o.client_key;
            orders_[o.client_key] = o;
        } else if (r.type == "exec_submitted") {
            if (f.size() != 2)
                throw std::runtime_error("malformed submit record");
            require(f[0]).broker_order_id = broker_id(f[1]);
        } else if (r.type == "exec_status") {
            if (f.size() < 4)
                throw std::runtime_error("malformed status record");
            auto &o = require(f[0]);
            o.status = status_from_int(std::stoi(f[1]));
            o.filled = number(f[2], "filled quantity");
            o.avg_price = number(f[3], "average price");
            o.updated_s = static_cast<std::int64_t>(number(r.timestamp, "status timestamp"));
            // The cancel budget is measured from when the cancel was requested, so that
            // instant has to survive a restart too.
            if (o.status == ExecStatus::CancelPending)
                o.cancel_requested_s = o.updated_s;
            if (f.size() > 4 && !f[4].empty())
                o.note = f[4];
        } else if (r.type == "exec_fill") {
            if (f.size() != 5)
                throw std::runtime_error("malformed fill record");
            if (by_exec_id_.contains(f[1]))
                continue; // a duplicate record must never be applied twice
            const auto &o = require(f[0]);
            const double quantity = number(f[2], "fill quantity");
            const double price = number(f[3], "fill price");
            const auto at = static_cast<std::int64_t>(number(r.timestamp, "fill timestamp"));
            by_exec_id_[f[1]] = o.client_key;
            execution_time_[f[1]] = at;
            const double realised = apply_fill(o.order.ticker, f[4] == "buy" ? Side::Buy : Side::Sell,
                                               quantity, price, o.order.multiplier);
            daily_gross_[trading_day_key(at)] += realised;
            booked[o.client_key] += quantity;
            if (auto pending = pending_commission_.find(f[1]); pending != pending_commission_.end()) {
                daily_fees_[trading_day_key(at)] += pending->second;
                pending_commission_.erase(pending);
            }
        } else if (r.type == "exec_commission") {
            if (f.size() != 2)
                throw std::runtime_error("malformed commission record");
            attribute_commission(f[0], number(f[1], "commission"));
        } else if (r.type == "exec_quarantine") {
            auto &o = require(f[0]);
            o.status = ExecStatus::Quarantined;
            o.note = f.size() > 1 ? f[1] : std::string{};
        } else if (r.type == "exec_day") {
            if (!f.empty())
                current_day_ = f[0];
        } else if (r.type == "exec_kill") {
            halted_ = true;
            halt_reason_ = f.empty() ? "killed" : f[0];
        } else if (r.type == "exec_operator_halt") {
            halted_ = true;
            operator_halt_ = true;
            halt_reason_ = f.empty() ? "operator kill" : f[0];
        } else if (r.type == "exec_resume") {
            // Deliberately does NOT clear the halt. A previous process reconciled once;
            // this one has no evidence about what the broker did while it was down, so it
            // must reconcile again before any submission. (The record stays in the journal
            // as history.) Only an operator resume record clears the operator flag, so a
            // restarted process may reconcile without resurrecting a halt the operator lifted.
            if (!f.empty() && f[0] == "operator")
                operator_halt_ = false;
        }
    }
    // Anything still working was interrupted mid-flight: its submit may or may not have
    // reached the broker. Quarantine it rather than assume either way.
    bool unresolved = false;
    for (auto &[key, o] : orders_) {
        if (working(o.status)) {
            o.status = ExecStatus::Quarantined;
            o.note = "state unknown after restart; reconcile before trading";
        }
        // A status record may claim a fill whose execution record never landed: the
        // journal is then internally inconsistent and cannot be trusted for accounting.
        if (std::abs(booked[key] - o.filled) > 1e-9) {
            o.status = ExecStatus::Quarantined;
            o.note = "journal reports " + std::to_string(o.filled) + " filled but books " +
                     std::to_string(booked[key]) + "; manual reconciliation required";
        }
        if (o.status == ExecStatus::Quarantined)
            unresolved = true;
    }
    // Per-order commission is a derived field: it is rebuilt from the execution records at
    // the end of replay, otherwise a restart would report every order as commission-free
    // while the account total stayed right.
    for (const auto &[exec_id, amount] : commissions_) {
        const auto owner = by_exec_id_.find(exec_id);
        if (owner == by_exec_id_.end())
            continue;
        if (auto it = orders_.find(owner->second); it != orders_.end())
            it->second.commission += amount;
    }
    if (!pending_commission_.empty()) {
        accounting_incomplete_ = true;
        halted_ = true;
        halt_reason_ = "commission recorded for an execution that is not in the journal";
    }
    if (unresolved) {
        halted_ = true;
        // Keep an operator's persisted kill reason: it explains why the session stopped in
        // the first place, and quarantine explains why it cannot simply resume.
        const std::string tail = "unresolved order from a previous session; reconcile before trading";
        halt_reason_ = halt_reason_.empty() ? tail : halt_reason_ + "; " + tail;
    }
}

void ExecutionEngine::journal_exec(const ExecOrder &o, const std::string &type,
                                   const std::string &extra) {
    std::string payload;
    if (type == "exec_intent") {
        std::ostringstream p;
        p << o.client_key << '|' << o.order.ticker << '|' << (o.order.side == Side::Buy ? "buy" : "sell")
          << '|' << (o.order.type == OrderType::Limit   ? "limit"
                     : o.order.type == OrderType::Stop ? "stop"
                                                       : "market")
          << '|' << o.order.quantity
          << '|' << o.order.limit_price.value_or(0.0) << '|' << o.order.multiplier << '|' << o.created_s
          << '|' << o.order.id << '|' << (o.order.reduce_only ? 1 : 0) << '|' << o.order.stop_price.value_or(0.0)
          << '|' << clean(o.order.oca_group);
        payload = p.str();
    } else if (type == "exec_status") {
        std::ostringstream p;
        p << o.client_key << '|' << static_cast<int>(o.status) << '|' << o.filled << '|' << o.avg_price
          << '|' << clean(o.note);
        payload = p.str();
    } else if (type == "exec_submitted") {
        payload = o.client_key + "|" + std::to_string(o.broker_order_id);
    } else if (type == "exec_quarantine") {
        payload = o.client_key + "|" + clean(o.note);
    } else {
        payload = clean(extra);
    }
    journal_.append({0, std::to_string(o.updated_s), type, payload});
}

ExecOrder &ExecutionEngine::require(const std::string &client_key) {
    auto it = orders_.find(client_key);
    if (it == orders_.end())
        throw std::runtime_error("unknown client order key: " + client_key);
    return it->second;
}

void ExecutionEngine::set_state(ExecOrder &o, ExecStatus status, std::int64_t now_s, std::string note) {
    if (status == ExecStatus::CancelPending && o.cancel_requested_s == 0)
        o.cancel_requested_s = now_s;
    o.status = status;
    o.updated_s = now_s;
    if (!note.empty())
        o.note = std::move(note);
    journal_exec(o, "exec_status");
}

void ExecutionEngine::fail_closed(const std::string &reason) {
    halted_ = true;
    halt_reason_ = reason;
    journal_.append({0, std::to_string(clock_()), "exec_kill", clean(reason)});
}

bool ExecutionEngine::outstanding_exceeded() const {
    int count = 0;
    for (const auto &[key, o] : orders_)
        if (working(o.status))
            ++count;
    return count >= limits_.max_outstanding_orders;
}

bool ExecutionEngine::healthy() const {
    if (halted_)
        return false;
    for (const auto &[key, o] : orders_)
        if (o.status == ExecStatus::Quarantined || o.status == ExecStatus::Submitting ||
            o.status == ExecStatus::Intent)
            return false;
    return true;
}

ExecCheck ExecutionEngine::check(const Order &intent, double price, bool price_fresh,
                                 std::int64_t now_s) const {
    // Legacy form: "fresh" means a delayed-grade mark taken now. Callers that know the real
    // provenance use the PriceMark overload, which can refuse a close or an operator mark.
    return check(intent,
                 PriceMark{price, price_fresh ? PriceSource::Delayed : PriceSource::Missing, now_s},
                 now_s);
}

ExecCheck ExecutionEngine::check(const Order &intent, const PriceMark &mark,
                                 std::int64_t now_s) const {
    const double price = mark.price;
    ExecCheck out;
    out.trading_day = current_day_.empty() ? trading_day_key(now_s) : current_day_;
    out.realized_today = realized_today(now_s);
    auto block = [&](std::string reason) {
        out.allowed = false;
        out.reason = std::move(reason);
        return out;
    };
    if (!std::isfinite(intent.quantity) || intent.quantity <= 0 || !std::isfinite(intent.multiplier) ||
        intent.multiplier <= 0)
        return block("invalid quantity or multiplier");
    if (intent.type == OrderType::Limit &&
        (!intent.limit_price || !std::isfinite(*intent.limit_price) || *intent.limit_price <= 0))
        return block("invalid limit price");
    if (intent.type == OrderType::Stop &&
        (!intent.stop_price || !std::isfinite(*intent.stop_price) || *intent.stop_price <= 0))
        return block("invalid stop price");
    // Computed before any gate so a preview can always show the exposure it is refusing.
    const double ref_price = intent.type == OrderType::Limit && intent.limit_price ? *intent.limit_price
                           : intent.type == OrderType::Stop && intent.stop_price  ? *intent.stop_price
                                                                                  : price;
    out.notional = intent.quantity * ref_price * intent.multiplier;
    out.baseline_loaded = external_.has_value();
    out.external_position = external_position(intent.ticker);
    out.external_notional = external_notional();
    out.external_notional_bound = external_notional_bound();
    out.external_marks = external_marks();
    // Exposure is computed before the gates so a blocked preview still shows what it refused.
    out.gross_after = managed_gross() + out.notional;
    out.account_gross_after = out.gross_after + out.external_notional_bound;
    out.cash = cash_;
    out.cash_known = cash_known_;
    out.price_source = mark.source;
    out.price_uncertainty = price_uncertainty(mark, limits_.price_policy);
    out.unrealized_at_mark = unrealized_at(intent.ticker, price);
    out.daily_loss_measure = out.realized_today +
                             (limits_.include_unrealized_in_daily_loss ? out.unrealized_at_mark : 0.0);
    const double pos_now = position(intent.ticker);
    const bool reducing = std::abs(pos_now) > 1e-9 &&
                          ((intent.side == Side::Sell && pos_now > 0) || (intent.side == Side::Buy && pos_now < 0)) &&
                          intent.quantity <= std::abs(pos_now) + 1e-9;
    if (halted_ && !(limits_.allow_reducing_when_halted && reducing))
        return block("halted: " + halt_reason_);
    if (auto problem = price_problem(mark, now_s, limits_.price_policy,
                                     !(limits_.allow_non_live_price_for_reducing && reducing));
        !problem.empty())
        return block(problem);
    if (!std::isfinite(out.notional) || out.notional > limits_.max_order_notional)
        return block("order notional limit");
    if (outstanding_exceeded())
        return block("maximum outstanding orders reached");

    double working_qty = 0;
    for (const auto &[key, o] : orders_)
        if (o.order.ticker == intent.ticker && working(o.status))
            working_qty += o.order.side == Side::Buy ? o.order.quantity - o.filled
                                                     : o.filled - o.order.quantity;
    out.projected_position = position(intent.ticker) + working_qty +
                             (intent.side == Side::Buy ? intent.quantity : -intent.quantity);
    if (limits_.max_position_contracts > 0 &&
        std::abs(out.projected_position) > limits_.max_position_contracts + 1e-9)
        return block("position size limit");

    // Approved external inventory is not a resource. An order that lands the strategy on
    // the other side of a human holding would net to a smaller number at the broker and
    // let that holding quietly finance the strategy's position.
    const double external = external_position(intent.ticker);
    if (std::abs(external) > 1e-9 && out.projected_position * external < -1e-9)
        return block("order would offset an approved external holding in the same contract");

    if (limits_.max_gross_notional > 0 && out.gross_after > limits_.max_gross_notional + 1e-9)
        return block("strategy gross exposure limit");
    if (limits_.max_account_gross_notional > 0 &&
        out.account_gross_after > limits_.max_account_gross_notional + 1e-9)
        return block("account gross exposure limit (includes external holdings)");
    if (limits_.require_cash_coverage) {
        if (!cash_known_)
            return block("cash not verified in a broker snapshot");
        if (cash_ - out.notional < limits_.min_cash_buffer - 1e-9)
            return block("insufficient verified cash for the order");
    }
    // The loss limit stops risk-increasing orders. It must never stop an order that reduces or
    // closes a position: a limit that trapped a losing position would be the opposite of risk
    // control. Reducing means the opposite side, no larger than the position open.
    {
        if (!reducing && limits_.max_daily_realized_loss > 0 &&
            out.daily_loss_measure <= -limits_.max_daily_realized_loss)
            return block(limits_.include_unrealized_in_daily_loss ? "daily loss limit (realised + open)"
                                                                  : "daily realised loss limit");
    }
    if (gate_) {
        if (auto reason = gate_(intent))
            return block(*reason);
    }
    out.allowed = true;
    out.reason = "approved";
    return out;
}

ExecResult ExecutionEngine::submit(Order intent, double price, bool price_fresh, std::int64_t now_s) {
    return submit(std::move(intent),
                  PriceMark{price, price_fresh ? PriceSource::Delayed : PriceSource::Missing, now_s}, now_s);
}

ExecResult ExecutionEngine::submit(Order intent, const PriceMark &mark, std::int64_t now_s) {
    block_reason_.clear();
    if (!opened_)
        throw std::logic_error("execution engine not opened");
    if (intent.client_key.empty()) {
        std::string key;
        do {
            key = "paper-" + std::to_string(orders_.size() + 1);
        } while (orders_.contains(key));
        intent.client_key = key;
    }
    // Idempotency: a key that exists in any state is refused. No resubmission, ever.
    if (orders_.contains(intent.client_key))
        return ExecResult::Duplicate;
    if (broker_.read_only()) {
        block_reason_ = "broker is read-only";
        return ExecResult::Blocked;
    }
    roll_day(now_s);
    const auto verdict = check(intent, mark, now_s);
    if (!verdict.allowed) {
        block_reason_ = verdict.reason;
        return ExecResult::Blocked;
    }
    if (intent.id == 0) {
        OrderId next = 1;
        for (const auto &[k, existing] : orders_)
            next = std::max(next, static_cast<OrderId>(existing.order.id + 1));
        intent.id = next;
    }
    ExecOrder o;
    o.client_key = intent.client_key;
    o.order = intent;
    o.order.client_key = intent.client_key;
    o.created_s = now_s;
    o.updated_s = now_s;
    journal_exec(o, "exec_intent");
    orders_[o.client_key] = o;

    auto &live = orders_.at(o.client_key);
    by_local_id_[live.order.id] = live.client_key;
    set_state(live, ExecStatus::Submitting, now_s);
    try {
        broker_.submit(live.order);
    } catch (const std::exception &e) {
        live.note = std::string("submit raised: ") + e.what();
        set_state(live, ExecStatus::Quarantined, now_s);
        journal_exec(live, "exec_quarantine");
        fail_closed("submit outcome unknown for " + live.client_key + ": " + e.what());
        return ExecResult::Failed;
    }
    return ExecResult::Submitted;
}

void ExecutionEngine::cancel(const std::string &client_key, std::int64_t now_s) {
    auto &o = require(client_key);
    if (is_terminal(o.status) || o.status == ExecStatus::Quarantined)
        return;
    if (broker_.read_only()) {
        fail_closed("cancel refused for " + client_key + ": broker is read-only");
        return;
    }
    o.cancel_requested_s = now_s;
    set_state(o, ExecStatus::CancelPending, now_s);
    try {
        broker_.cancel(o.order.id);
    } catch (const std::exception &e) {
        o.note = std::string("cancel raised: ") + e.what();
        set_state(o, ExecStatus::Quarantined, now_s);
        journal_exec(o, "exec_quarantine");
        fail_closed("cancel outcome unknown for " + client_key + ": " + e.what());
    }
}

void ExecutionEngine::on_update(const OrderUpdate &update, std::int64_t now_s) {
    auto it = by_local_id_.find(update.order_id);
    if (it == by_local_id_.end()) {
        fail_closed("status update for unknown broker order id " + std::to_string(update.order_id));
        return;
    }
    auto &o = require(it->second);
    if (is_terminal(o.status))
        return;
    if (update.filled_quantity < o.filled - 1e-9 || update.filled_quantity > o.order.quantity + 1e-9) {
        fail_closed("invalid cumulative fill for " + o.client_key);
        return;
    }
    // Quantity is booked from execution reports only. orderStatus's cumulative filled
    // figure is a cross-check: applying both would double count a fill.
    ExecStatus next = o.status;
    switch (update.status) {
    case OrderStatus::PendingSubmit: next = ExecStatus::Submitting; break;
    case OrderStatus::Submitted:
        next = o.filled > 0 ? ExecStatus::PartiallyFilled : ExecStatus::Acknowledged;
        break;
    case OrderStatus::PartiallyFilled: next = ExecStatus::PartiallyFilled; break;
    case OrderStatus::Filled:
        if (o.filled < o.order.quantity - 1e-9) {
            o.note = "broker reports filled but executions are missing";
            set_state(o, ExecStatus::Quarantined, now_s);
            journal_exec(o, "exec_quarantine");
            fail_closed("filled order " + o.client_key + " has no matching execution report");
            return;
        }
        next = ExecStatus::Filled;
        break;
    case OrderStatus::PendingCancel: next = ExecStatus::CancelPending; break;
    case OrderStatus::Cancelled: next = ExecStatus::Cancelled; break;
    case OrderStatus::Rejected: next = ExecStatus::Rejected; break;
    case OrderStatus::Unknown: return; // never overwrite a known state with an unknown one
    }
    if (o.filled >= o.order.quantity - 1e-9 && next != ExecStatus::CancelPending)
        next = ExecStatus::Filled;
    set_state(o, next, now_s, update.reason);
}

void ExecutionEngine::on_fill(const Fill &fill, std::int64_t now_s) {
    auto known = by_exec_id_.find(fill.execution_id);
    if (known != by_exec_id_.end())
        return; // duplicate execution report; already applied
    const auto key = key_for_fill(fill);
    if (key.empty()) {
        fail_closed("execution " + fill.execution_id + " does not match a journaled order");
        return;
    }
    book_fill(require(key), fill, now_s);
}

std::string ExecutionEngine::key_for_fill(const Fill &fill) const {
    // 1. The durable key the broker echoes (IBKR orderRef). Survives a gateway restart,
    //    which rotates broker order ids, so it is the only identifier safe across one.
    if (!fill.client_key.empty() && orders_.contains(fill.client_key))
        return fill.client_key;
    // 2. The broker order id journaled at submission (exec_submitted). Stable within the
    //    broker session that issued it.
    for (const auto &[k, o] : orders_)
        if (o.broker_order_id >= 0 && static_cast<long>(fill.order_id) == o.broker_order_id)
            return k;
    // 3. The in-session local id the live callback path already maps.
    for (const auto &[k, o] : orders_)
        if (static_cast<long>(o.order.id) == static_cast<long>(fill.order_id))
            return k;
    return {};
}

void ExecutionEngine::mark_unexpected(const std::string &reason) {
    reconciliation_required_ = true;
    reconciliation_reason_ = reason;
    fail_closed(reason);
}

void ExecutionEngine::acknowledge_reconciliation(const std::string &note, std::int64_t now_s) {
    if (!reconciliation_required_)
        return;
    reconciliation_required_ = false;
    reconciliation_reason_.clear();
    journal_.append({0, std::to_string(now_s), "exec_unexpected_ack", clean(note)});
}

void ExecutionEngine::book_fill(ExecOrder &o, const Fill &fill, std::int64_t now_s) {
    if (fill.quantity <= 0) {
        fail_closed("non-positive execution quantity for " + o.client_key);
        return;
    }
    // A local guard cannot undo a broker fill. When the broker reports more than the order
    // allowed, the full execution is booked so the ledger matches the account, and the excess
    // is flagged: automated orders stop and an operator has to reconcile.
    const bool excess = o.filled + fill.quantity > o.order.quantity + 1e-9;
    const double position_before = position(o.order.ticker);
    const double prior = o.filled;
    o.filled += fill.quantity;
    o.avg_price = (o.avg_price * prior + fill.price * fill.quantity) / o.filled;
    o.updated_s = now_s;
    by_exec_id_[fill.execution_id] = o.client_key;
    execution_time_[fill.execution_id] = now_s;
    // A late execution can arrive after the broker already confirmed a cancellation: it
    // raises the filled quantity, but it must not turn a settled order back into a working
    // one, which would hold an outstanding-order slot forever.
    if (o.filled >= o.order.quantity - 1e-9)
        o.status = ExecStatus::Filled;
    else if (!is_terminal(o.status) && o.status != ExecStatus::CancelPending)
        o.status = ExecStatus::PartiallyFilled;
    journal_exec(o, "exec_status");
    journal_.append({0, std::to_string(now_s), "exec_fill",
                     o.client_key + "|" + clean(fill.execution_id) + "|" + std::to_string(fill.quantity) +
                         "|" + std::to_string(fill.price) + "|" + (fill.side == Side::Buy ? "buy" : "sell")});
    const auto day = trading_day_key(now_s);
    daily_gross_[day] += apply_fill(o.order.ticker, fill.side, fill.quantity, fill.price, o.order.multiplier);
    const double position_after = position(o.order.ticker);
    if (excess)
        mark_unexpected("broker execution " + fill.execution_id + " exceeds order " + o.client_key +
                        " (" + std::to_string(o.filled) + " of " + std::to_string(o.order.quantity) + ")");
    else if (o.order.reduce_only && std::abs(position_before) < 1e-9 && std::abs(position_after) > 1e-9)
        mark_unexpected("reduce-only order " + o.client_key + " filled " + fill.execution_id +
                        " with no position to reduce (" + std::to_string(position_before) + " to " +
                        std::to_string(position_after) + ")");
    else if (o.order.reduce_only && position_before * position_after < 0)
        mark_unexpected("reduce-only order " + o.client_key + " reversed the position (" +
                        std::to_string(position_before) + " to " + std::to_string(position_after) + ")");
    else if (limits_.disallow_position_reversal && position_before * position_after < 0)
        mark_unexpected("execution " + fill.execution_id + " reversed the position on " + o.client_key +
                        " (" + std::to_string(position_before) + " to " + std::to_string(position_after) + ")");
    // A commission that arrived before this execution is attributed now, to the fill's day.
    if (auto pending = pending_commission_.find(fill.execution_id); pending != pending_commission_.end()) {
        daily_fees_[day] += pending->second;
        o.commission += pending->second; // the order's own fee total must reflect it too
        pending_commission_.erase(pending);
    }
}

void ExecutionEngine::book_recovered_executions(const BrokerSnapshot &snapshot, std::int64_t now_s) {
    // Booked before open orders are adopted and positions compared: otherwise a fill that
    // happened while this process was down is invisible - the order simply vanishes from
    // the broker's open orders and the position mismatch halts with no way to explain it.
    for (const auto &fill : snapshot.executions) {
        if (by_exec_id_.contains(fill.execution_id))
            continue; // already booked live, or reported twice by the broker
        auto key = key_for_fill(fill);
        if (key.empty()) {
            fail_closed("broker execution " + fill.execution_id + " (order " +
                        std::to_string(fill.order_id) + ") belongs to no journaled order");
            throw std::runtime_error("unattributable execution " + fill.execution_id +
                                     "; reconcile manually before trading");
        }
        auto &o = require(key);
        if (fill.ticker != 0 && fill.ticker != o.order.ticker) {
            fail_closed("execution " + fill.execution_id + " is for a contract this order did not trade");
            throw std::runtime_error("execution contract mismatch for " + o.client_key);
        }
        book_fill(o, fill, now_s);
    }
}

void ExecutionEngine::on_commission(const Commission &commission) {
    // A commission report can arrive before the execution it belongs to, or be corrected
    // later. attribute_commission() applies the delta to the execution's trading day, so
    // ordering and corrections both work; an unattributed one stays pending and is
    // reported at the next restart rather than guessed at.
    attribute_commission(commission.execution_id, commission.amount);
    auto time = execution_time_.find(commission.execution_id);
    const auto stamp = time == execution_time_.end() ? clock_() : time->second;
    auto owner = by_exec_id_.find(commission.execution_id);
    if (owner != by_exec_id_.end()) {
        auto &o = require(owner->second);
        o.commission = 0;
        for (const auto &[id, amount] : commissions_) {
            // A commission can name an execution that has not been booked yet (it arrived
            // first). That one is pending, not attributable: skip it rather than throw.
            const auto exec = by_exec_id_.find(id);
            if (exec != by_exec_id_.end() && exec->second == o.client_key)
                o.commission += amount;
        }
    }
    journal_.append({0, std::to_string(stamp), "exec_commission",
                     clean(commission.execution_id) + "|" + std::to_string(commission.amount)});
}

void ExecutionEngine::reconcile(const BrokerSnapshot &snapshot, std::int64_t now_s) {
    if (!snapshot.complete)
        throw std::runtime_error("reconciliation requires a complete broker snapshot");
    if (snapshot.account != account_)
        throw std::runtime_error("snapshot account '" + snapshot.account + "' does not match '" +
                                 account_ + "'");
    if (!std::isfinite(snapshot.cash))
        throw std::runtime_error("broker snapshot has no usable cash figure");
    if (!snapshot.executions_complete) {
        fail_closed("broker snapshot carried no complete execution history");
        throw std::runtime_error(
            "reconciliation requires a complete execution history: an empty list is not evidence "
            "that nothing filled");
    }
    cash_ = snapshot.cash;
    cash_known_ = true;

    // Book the broker's executions before anything is inferred from open orders or
    // positions. A fill that happened while this process was down is otherwise invisible.
    const std::string prior_halt = halt_reason_;
    book_recovered_executions(snapshot, now_s);
    // An overfill is booked and flagged: reconciliation continues so the position is verified,
    // and the flag keeps automated orders stopped. Any other new halt (an execution nobody can
    // attribute) still stops reconciliation here.
    if (halted_ && halt_reason_ != prior_halt && !reconciliation_required_)
        throw std::runtime_error("recovered execution could not be booked: " + halt_reason_);

    // Every open order the broker reports must be one we journaled.
    for (const auto &open : snapshot.open_orders) {
        if (!orders_.contains(open.order.client_key)) {
            fail_closed("external order in paper account: " + open.order.client_key);
            throw std::runtime_error("external order detected; reconcile manually in TWS");
        }
    }
    // Adopt what the broker still shows working, quarantine what it does not. Nothing is
    // assumed: an order absent from the snapshot may have filled or been cancelled while
    // we were disconnected, and only a human (or a later execution report) can say which.
    for (auto &[key, o] : orders_) {
        if (is_terminal(o.status) || o.status == ExecStatus::Intent)
            continue; // terminal is settled; Intent never reached the broker
        const auto match = std::find_if(snapshot.open_orders.begin(), snapshot.open_orders.end(),
                                        [&](const OrderState &s) { return s.order.client_key == key; });
        if (match == snapshot.open_orders.end()) {
            o.note = "not present in broker open orders; state unknown";
            o.updated_s = now_s;
            set_state(o, ExecStatus::Quarantined, now_s);
            journal_exec(o, "exec_quarantine");
            continue;
        }
        if (match->filled_quantity > o.filled + 1e-9) {
            // The broker has fills we never booked as executions: the book cannot be
            // trusted, so stop rather than rewrite history from a snapshot.
            o.note = "broker reports " + std::to_string(match->filled_quantity) +
                     " filled but no execution record was received";
            set_state(o, ExecStatus::Quarantined, now_s);
            journal_exec(o, "exec_quarantine");
            fail_closed("missing execution for " + key + "; reconcile manually");
            throw std::runtime_error("broker quantity exceeds booked executions");
        }
        // Re-attach our local id so fills and status updates can be attributed again.
        o.broker_order_id = static_cast<long>(match->order.id);
        by_local_id_[o.order.id] = key;
        broker_.adopt(o.order.id, key);
        o.updated_s = now_s;
        o.status = o.filled > 0 ? ExecStatus::PartiallyFilled : ExecStatus::Acknowledged;
        journal_exec(o, "exec_status");
    }

    // A position the adapter could not even map to an instrument is unexplainable by
    // construction; stop before considering the account usable.
    if (!snapshot.unknown_positions.empty()) {
        std::string detail;
        for (const auto &[con_id, qty] : snapshot.unknown_positions)
            detail += (detail.empty() ? "" : ", ") + std::to_string(con_id) + "=" + std::to_string(qty);
        fail_closed("position in an instrument outside the catalogue: " + detail);
        throw std::runtime_error("unmapped broker position (" + detail + "); reconcile manually");
    }
    // An approved external holding is only usable if the broker describes the same
    // contract: a baseline describing a different instrument would make the quantity
    // comparison meaningless while still looking reconciled.
    if (external_) {
        for (const auto &h : external_->holdings) {
            const auto meta = snapshot.position_meta.find(h.ticker);
            if (meta == snapshot.position_meta.end()) {
                fail_closed("cannot verify metadata for approved external holding " + h.symbol);
                throw std::runtime_error("broker did not describe external holding " + h.symbol +
                                         "; refusing to reconcile on unverified metadata");
            }
            if (meta->second.con_id != h.con_id) {
                fail_closed("external baseline con_id " + std::to_string(h.con_id) +
                            " but broker reports " + std::to_string(meta->second.con_id));
                throw std::runtime_error("external baseline metadata disagrees with the broker");
            }
            if (std::abs(meta->second.multiplier - h.multiplier) > 1e-9) {
                fail_closed("external baseline multiplier " + std::to_string(h.multiplier) +
                            " but broker reports " + std::to_string(meta->second.multiplier));
                throw std::runtime_error("external baseline metadata disagrees with the broker");
            }
            if (!meta->second.currency.empty() && meta->second.currency != h.currency) {
                fail_closed("external baseline currency " + h.currency + " but broker reports " +
                            meta->second.currency);
                throw std::runtime_error("external baseline metadata disagrees with the broker");
            }
        }
        for (const auto &h : external_->holdings) {
            if (snapshot.unknown_positions.contains(h.con_id)) {
                fail_closed("approved external holding " + h.symbol +
                            " is outside the instrument catalogue for this run");
                throw std::runtime_error("external holding " + h.symbol +
                                         " is not in the catalogue; add it and reconcile again");
            }
        }
    }

    // A baseline mark that cannot be priced under the policy would make account exposure a
    // guess, so it is not reconcilable evidence.
    if (external_) {
        for (const auto &h : external_->holdings) {
            PriceMark mark{h.mark_price, price_source_from_string(h.mark_source), h.mark_s};
            std::string problem = price_problem(mark, now_s, limits_.price_policy, false);
            if (problem.empty() && limits_.max_external_mark_age_s > 0 &&
                now_s - h.mark_s > limits_.max_external_mark_age_s)
                problem = "mark is older than " + std::to_string(limits_.max_external_mark_age_s / 86400) +
                          " days";
            if (!problem.empty()) {
                fail_closed("external holding " + h.symbol + " has no usable mark: " + problem);
                throw std::runtime_error("external baseline mark is not usable");
            }
        }
    }

    // Broker positions must equal managed (journaled) + explicitly approved external,
    // contract by contract. Anything else - a new holding, a changed quantity, a vanished
    // one - stops the engine until a human explains it.
    std::set<std::uint64_t> tickers;
    for (const auto &[ticker, pos] : book_)
        if (std::abs(pos.quantity) > 1e-9)
            tickers.insert(ticker);
    for (const auto &[ticker, qty] : snapshot.positions)
        if (std::abs(qty) > 1e-9)
            tickers.insert(ticker);
    if (external_)
        for (const auto &h : external_->holdings)
            tickers.insert(h.ticker);
    for (const auto ticker : tickers) {
        const auto broker_it = snapshot.positions.find(ticker);
        const double broker = broker_it == snapshot.positions.end() ? 0.0 : broker_it->second;
        const double managed = position(ticker);
        const double external = external_position(ticker);
        const double expected = managed + external;
        if (std::abs(broker - expected) <= 1e-9)
            continue;
        std::string detail = "ticker " + std::to_string(ticker) + ": broker " + std::to_string(broker) +
                             ", managed " + std::to_string(managed) + ", approved external " +
                             std::to_string(external);
        if (std::abs(external) > 1e-9 && std::abs(managed) <= 1e-9)
            fail_closed("approved external holding changed at the broker (" + detail + ")");
        else if (std::abs(external) > 1e-9)
            fail_closed("managed and external position no longer sum to the broker position (" +
                        detail + ")");
        else if (std::abs(managed) > 1e-9)
            fail_closed("managed position mismatch (" + detail + ")");
        else
            fail_closed("unexplained position in broker account (" + detail + ")");
        throw std::runtime_error("position reconciliation mismatch; do not trade until resolved");
    }
    if (!reconciliation_required_ && !operator_halt_) {
        halted_ = false;
        halt_reason_.clear();
    }
    if (external_)
        journal_.append({0, std::to_string(now_s), "exec_baseline",
                         "fingerprint=" + external_->account_fingerprint + "|holdings=" +
                             std::to_string(external_->holdings.size()) + "|checksum=" +
                             external_->checksum});
    journal_.append({0, std::to_string(now_s), "exec_resume", "reconciled"});
}

void ExecutionEngine::tick(std::int64_t now_s) {
    if (opened_)
        roll_day(now_s);
    for (auto &[key, o] : orders_) {
        if (o.status == ExecStatus::Submitting && now_s - o.updated_s > limits_.ack_timeout_s) {
            o.note = "no acknowledgement within " + std::to_string(limits_.ack_timeout_s) + "s";
            set_state(o, ExecStatus::Quarantined, now_s);
            journal_exec(o, "exec_quarantine");
            fail_closed("unacknowledged order " + key + "; not resent, reconcile manually");
        } else if (o.status == ExecStatus::CancelPending &&
                   now_s - (o.cancel_requested_s > 0 ? o.cancel_requested_s : o.updated_s) >
                       limits_.cancel_timeout_s) {
            o.note = "cancel not confirmed within " + std::to_string(limits_.cancel_timeout_s) + "s";
            set_state(o, ExecStatus::Quarantined, now_s);
            journal_exec(o, "exec_quarantine");
            fail_closed("unconfirmed cancel for " + key + "; reconcile manually");
        }
    }
}

void ExecutionEngine::kill(std::string reason) {
    if (reason.empty())
        reason = "operator kill";
    fail_closed(reason);
    // A separate durable record: an operator halt must survive a clean reconcile, unlike a
    // transport/internal fail-closed halt which reconcile is allowed to clear.
    operator_halt_ = true;
    journal_.append({0, std::to_string(clock_()), "exec_operator_halt", clean(reason)});
}

void ExecutionEngine::resume() {
    for (const auto &[key, o] : orders_)
        if (o.status == ExecStatus::Quarantined || o.status == ExecStatus::Submitting)
            throw std::runtime_error("cannot resume while " + key + " is unresolved");
    if (reconciliation_required_)
        throw std::runtime_error("unexpected broker execution must be acknowledged before resuming: " +
                                 reconciliation_reason_);
    halted_ = false;
    halt_reason_.clear();
    operator_halt_ = false;
    journal_.append({0, std::to_string(clock_()), "exec_resume", "operator"});
}

std::vector<ExecOrder> ExecutionEngine::orders() const {
    std::vector<ExecOrder> out;
    for (const auto &[key, o] : orders_)
        out.push_back(o);
    return out;
}

std::vector<ExecOrder> ExecutionEngine::unresolved() const {
    std::vector<ExecOrder> out;
    for (const auto &[key, o] : orders_)
        if (!is_terminal(o.status))
            out.push_back(o);
    return out;
}

std::optional<ExecOrder> ExecutionEngine::find(const std::string &client_key) const {
    auto it = orders_.find(client_key);
    if (it == orders_.end())
        return std::nullopt;
    return it->second;
}


void ExecutionEngine::set_external_baseline(ExternalBaseline baseline) {
    if (opened_)
        throw std::logic_error("external baseline must be set before open()");
    if (baseline.account_fingerprint != account_fingerprint(account_) )
        throw std::invalid_argument("external baseline does not belong to account " +
                                    masked_account(account_));
    external_ = std::move(baseline);
}

double ExecutionEngine::external_position(std::uint64_t ticker) const {
    return external_ ? external_->quantity(ticker) : 0.0;
}

double ExecutionEngine::external_notional() const {
    if (!external_)
        return 0.0;
    double total = 0;
    for (const auto &h : external_->holdings)
        total += std::abs(h.quantity) * h.mark_price * h.multiplier;
    return total;
}

double ExecutionEngine::external_notional_bound() const {
    if (!external_)
        return 0.0;
    double total = 0;
    for (const auto &h : external_->holdings) {
        PriceMark mark{h.mark_price, price_source_from_string(h.mark_source), h.mark_s};
        total += std::abs(h.quantity) * h.mark_price * h.multiplier *
                 (1.0 + price_uncertainty(mark, limits_.price_policy));
    }
    return total;
}

std::string ExecutionEngine::external_marks() const {
    if (!external_)
        return {};
    std::string out;
    for (const auto &h : external_->holdings) {
        if (!out.empty())
            out += ", ";
        out += h.symbol + " " + h.mark_source + " " + std::to_string(h.mark_price);
    }
    return out;
}

double ExecutionEngine::managed_gross() const {
    double gross = 0;
    for (const auto &[ticker, pos] : book_)
        gross += std::abs(pos.quantity) * pos.average * pos.multiplier;
    return gross;
}

double ExecutionEngine::account_gross() const { return managed_gross() + external_notional_bound(); }

double ExecutionEngine::position(std::uint64_t ticker) const {
    auto it = book_.find(ticker);
    return it == book_.end() ? 0.0 : it->second.quantity;
}

double ExecutionEngine::realized_pnl(std::uint64_t ticker) const {
    auto it = realized_by_ticker_.find(ticker);
    const double gross = it == realized_by_ticker_.end() ? 0.0 : it->second;
    double fees = 0;
    for (const auto &[id, amount] : commissions_) {
        auto owner = by_exec_id_.find(id);
        if (owner == by_exec_id_.end())
            continue;
        auto order = orders_.find(owner->second);
        if (order != orders_.end() && order->second.order.ticker == ticker)
            fees += amount;
    }
    return gross - fees;
}

double ExecutionEngine::realized_pnl() const {
    double total = 0;
    for (const auto &[ticker, gross] : realized_by_ticker_)
        total += gross;
    return total - commission_total_;
}


double ExecutionEngine::apply_fill(std::uint64_t ticker, Side side, double quantity, double price,
                                   double multiplier) {
    auto &pos = book_[ticker];
    pos.multiplier = multiplier;
    const double signed_qty = side == Side::Buy ? quantity : -quantity;
    if (pos.quantity == 0 || (pos.quantity > 0) == (signed_qty > 0)) {
        const double total = pos.quantity + signed_qty;
        pos.average = (pos.average * std::abs(pos.quantity) + price * quantity) /
                      (std::abs(pos.quantity) + quantity);
        pos.quantity = total;
        if (std::abs(pos.quantity) < 1e-12) {
            pos.quantity = 0;
            pos.average = 0;
        }
        return 0.0; // opening or adding: no P&L yet
    }
    // Reducing (or flipping) the position realises P&L on the closed quantity.
    const double closing = std::min(std::abs(pos.quantity), quantity);
    const double direction = pos.quantity > 0 ? 1.0 : -1.0;
    const double realised = (price - pos.average) * closing * multiplier * direction;
    realized_by_ticker_[ticker] += realised;
    const double before = pos.quantity;
    pos.quantity += signed_qty;
    if (std::abs(pos.quantity) < 1e-12) {
        pos.quantity = 0;
        pos.average = 0;
    } else if ((before > 0) != (pos.quantity > 0)) {
        pos.average = price; // flipped through flat
    }
    return realised;
}

void ExecutionEngine::attribute_commission(const std::string &exec_id, double amount) {
    const double previous = commissions_.contains(exec_id) ? commissions_.at(exec_id) : 0.0;
    commissions_[exec_id] = amount;
    commission_total_ += amount - previous; // corrections are deltas, never double counts
    auto time = execution_time_.find(exec_id);
    if (time == execution_time_.end()) {
        pending_commission_[exec_id] = amount; // arrives before its execution
        return;
    }
    daily_fees_[trading_day_key(time->second)] += amount - previous;
    pending_commission_.erase(exec_id);
}

void ExecutionEngine::roll_day(std::int64_t now_s) {
    const auto day = trading_day_key(now_s);
    if (day == current_day_)
        return;
    current_day_ = day;
    // The marker makes a rollover visible in the journal and pins the day boundary that
    // was in force, so a later replay cannot silently reinterpret old records.
    journal_.append({0, std::to_string(now_s), "exec_day",
                         day + "|" + std::to_string(realized_today(now_s))});
}

double ExecutionEngine::average_price(std::uint64_t ticker) const {
    const auto it = book_.find(ticker);
    return it == book_.end() ? 0.0 : it->second.average;
}

double ExecutionEngine::unrealized_at(std::uint64_t ticker, double price) const {
    const auto it = book_.find(ticker);
    if (it == book_.end() || std::abs(it->second.quantity) < 1e-9)
        return 0.0;
    return (price - it->second.average) * it->second.quantity * it->second.multiplier;
}

double ExecutionEngine::realized_today(std::int64_t now_s) const {
    const auto day = trading_day_key(now_s);
    const double gross = daily_gross_.contains(day) ? daily_gross_.at(day) : 0.0;
    const double fees = daily_fees_.contains(day) ? daily_fees_.at(day) : 0.0;
    return gross - fees;
}

} // namespace algo
