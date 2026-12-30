#pragma once
// Receipt-time MNQ paper runner, v2. Disarmed prototype: it only ever acts through PaperTrader,
// which refuses unless armed, and its order tests run against the fake broker.
//
// v2 change: the protective stop is a RESTING STOP ORDER AT THE BROKER (OrderType::Stop, IBKR
// "STP"), placed as soon as the entry is terminal. It survives this process exiting, unlike the
// v1 runner-side stop. The target is still runner-managed: cancel the stop, wait for it to be
// terminal, then send the limit. That cancel-to-replace window is a documented unprotected period.
//
// Frozen rules (version 2, entry unchanged from v1):
//   entry      : signal received, quote live, age <= stale_cutoff_s, spread <= max_spread_ticks,
//                touch within max_entry_points of the level. Limit at the touch.
//   entry wait : unfilled remainder cancelled after entry_timeout_s; partial fills stand.
//   protection : once the entry is terminal with a position, a stop order for exactly |position|
//                rests at the broker at entry_price -/+ stop_points. After a restart it is only
//                re-placed if the broker no longer reports it working.
//   target     : a live quote touching target_r * stop distance cancels the stop; once the stop
//                is terminal (cancelled, or filled in the race) a limit at the target is sent for
//                whatever position is left. Nothing is sent if the position is gone.
//   flatten    : at the session deadline cancel the stop the same way, then send a market
//                reduce-only order for the whole position; retried once under a new key if
//                rejected, then HALT.
//   safety     : one exit at a time; every exit sized from the position at submission; a sign
//                flip, an overfill, a broker not ready or an unresolved engine HALT the runner
//                and engage the kill switch. Overfills are booked in full by the engine and
//                flagged: a local guard cannot undo a broker fill.
//   kill switch: blocks new entries only; protective exits and the flatten still run.
//
// Unprotected windows, documented rather than hidden:
//   - between the entry fill and the stop being acknowledged by the broker;
//   - between the stop cancel request and the target or flatten being acknowledged;
//   - if the stop is rejected or cancelled while a position is open the runner HALTS instead of
//     pretending the position is protected; re-arming is an operator action;
//   - the target and the flatten depend on this process being alive; only the stop does not.
#include "PaperTrial.hpp"
#include <cmath>
#include <optional>

namespace algo::paper {

struct Quote {
    double bid{}, ask{}, last{};
    PriceSource source{PriceSource::Missing};
    std::int64_t received_utc{};
    bool has_bid() const { return bid > 0; }
    bool has_ask() const { return ask > 0; }
};

struct RunnerRules {
    int max_spread_ticks{2};
    double max_entry_points{15.0};
    double stop_points{50.0};
    double target_r{2.0};
    int entry_timeout_s{60};
    // Broker-held OCA pair: stop and target both rest at the broker in one OCA group
    // (ocaType 1, cancel-with-block), instead of the runner cancelling the stop to place the
    // target. Off by default: the operator has not approved changing the exit mechanism.
    bool oca_pair{false};
};

class Runner {
  public:
    enum class Phase { Flat, Entering, Open, Exiting, Halted };
    enum class Pending { None, Target, Flatten, Protect };

    Runner(PaperTrader &trader, TrialConfig cfg, RunnerRules rules, std::string session,
           std::int64_t deadline_utc, std::int64_t close_utc, std::string audit_path)
        : trader_(trader), cfg_(std::move(cfg)), rules_(rules), session_(std::move(session)),
          deadline_(deadline_utc), close_(close_utc), audit_(std::move(audit_path)),
          oca_group_("mnq:" + session_ + ":oca") {}

    Phase phase() const { return phase_; }
    bool halted() const { return halted_; }
    const std::string &halt_reason() const { return halt_reason_; }
    const std::string &note() const { return note_; }
    Pending pending() const { return pending_; }
    const std::string &stop_key() const { return stop_key_; }

    bool disconnected() const { return disconnected_; }
    bool recovery_failed() const { return recovery_failed_; }

    // After a process restart and a clean reconcile by the caller: adopt the position, working
    // orders and verify protection against the journal. Nothing is ever re-sent because a
    // status is unknown. Returns true when the runner is usable; otherwise it stays halted and
    // alerts (the kill switch file carries the reason).
    bool recover(std::int64_t now_s) {
        disconnected_ = false;
        reconnect_pending_ = false;
        if (trader_.kill_switch_on()) {
            recovery_failed_ = true;
            halt("recovery failed: kill switch is engaged; recovery does not clear it");
            return false;
        }
        if (trader_.engine().halted()) {
            recovery_failed_ = true;
            halt("recovery failed: engine is halted: " + trader_.engine().halt_reason());
            return false;
        }
        const std::string open_problem = unresolved_problem();
        const std::string err =
            !open_problem.empty() ? open_problem : adopt_and_verify(now_s, std::nullopt);
        if (!err.empty()) {
            recovery_failed_ = true;
            halt("recovery failed: " + err);
            return false;
        }
        halted_ = false;
        halt_reason_.clear();
        emit("RECOVERED", now_s, "");
        return true;
    }

    // Reconnect after a gateway restart (or any transport loss): reconcile a FRESH, complete
    // broker snapshot - positions, executions and open orders - against the journal, then
    // check protective-order status. The snapshot must have been requested after reconnecting;
    // nothing is inferred from the pre-disconnect view. A failed reconciliation or any order
    // whose state cannot be established leaves the runner halted with an alert, and nothing is
    // resent or replaced. Safe to call on every reconnect: a second clean snapshot is a no-op.
    bool recover_on_reconnect(const BrokerSnapshot &snapshot, std::int64_t now_s,
                              const std::optional<Quote> &q = std::nullopt) {
        if (!reconnect_pending_ && !disconnected_) {
            note_ = "no reconnect recovery pending";
            return false;
        }
        if (recovery_failed_)
            return false; // already halted and alerted; an operator decides what happens next
        if (trader_.kill_switch_on())
            return fail_recovery("kill switch is engaged; recovery does not clear it");
        if (!snapshot.complete || !snapshot.executions_complete)
            return fail_recovery("incomplete broker snapshot");
        try {
            trader_.engine().reconcile(snapshot, now_s);
        } catch (const std::exception &e) {
            return fail_recovery(std::string("reconciliation: ") + e.what());
        }
        if (trader_.engine().reconciliation_required())
            return fail_recovery("broker execution needs operator acknowledgement: " +
                                 trader_.engine().reconciliation_reason());
        if (trader_.engine().halted())
            return fail_recovery("engine is halted: " + trader_.engine().halt_reason());
        const std::string open_problem = unresolved_problem();
        if (!open_problem.empty())
            return fail_recovery(open_problem);
        const std::string order_problem = verify_open_orders(snapshot);
        if (!order_problem.empty())
            return fail_recovery(order_problem);
        const std::string adopt_problem = adopt_and_verify(now_s, q);
        if (!adopt_problem.empty())
            return fail_recovery(adopt_problem);
        disconnected_ = false;
        reconnect_pending_ = false;
        halted_ = false;
        halt_reason_.clear();
        note_ = "recovered after reconnect with a fresh snapshot";
        emit("RECOVERED", now_s, "");
        return true;
    }

    // Returns true when an entry order was sent.
    bool on_signal(const Signal &sig, const Quote &q, std::int64_t now_s) {
        if (halted_ || phase_ != Phase::Flat)
            return false;
        if (trader_.kill_switch_on()) {
            skip(sig, now_s, "kill switch engaged");
            return false;
        }
        if (q.source != PriceSource::Live) {
            skip(sig, now_s, "no timely live quote");
            return false;
        }
        if (sig.decision_utc <= 0 || sig.decision_utc > now_s || q.received_utc <= 0 ||
            q.received_utc > now_s) {
            skip(sig, now_s, "signal or quote timestamp is invalid or in the future");
            return false;
        }
        if (!std::isfinite(q.bid) || !std::isfinite(q.ask) || !std::isfinite(sig.level) ||
            sig.level <= 0 || !std::isfinite(cfg_.tick_size) || cfg_.tick_size <= 0) {
            skip(sig, now_s, "invalid price or tick size");
            return false;
        }
        const auto on_tick = [&](double p) {
            const double ticks = p / cfg_.tick_size;
            return std::isfinite(ticks) && std::abs(ticks - std::round(ticks)) < 1e-7;
        };
        if (!on_tick(q.bid) || !on_tick(q.ask)) {
            skip(sig, now_s, "quote is off the contract tick grid");
            return false;
        }
        if (now_s - q.received_utc > cfg_.stale_cutoff_s) {
            skip(sig, now_s, "quote older than the stale cutoff");
            return false;
        }
        if (!q.has_bid() || !q.has_ask()) {
            skip(sig, now_s, "quote has no two-sided market");
            return false;
        }
        if (q.ask < q.bid || (q.ask - q.bid) > rules_.max_spread_ticks * cfg_.tick_size + 1e-9) {
            skip(sig, now_s, "spread wider than the limit");
            return false;
        }
        const bool is_long = sig.side == Side::Buy;
        const double touch = is_long ? q.ask : q.bid;
        const double moved = is_long ? touch - sig.level : sig.level - touch;
        if (moved > rules_.max_entry_points) {
            skip(sig, now_s, "quote moved past the cap");
            return false;
        }
        Signal order = sig;
        order.type = OrderType::Limit;
        order.limit_price = touch;
        order.tag = "entry";
        PriceMark mark{touch, q.source, q.received_utc};
        std::string why;
        if (trader_.submit_qty(order, cfg_.quantity, mark, now_s, why, false) != ExecResult::Submitted) {
            skip(sig, now_s, why.empty() ? "submission refused" : why);
            return false;
        }
        phase_ = Phase::Entering;
        entry_key_ = order.client_key();
        entry_side_ = order.side;
        entry_sent_ = now_s;
        note_ = "entry sent";
        emit("ENTRY_SENT", now_s, entry_key_);
        return true;
    }

    void tick(std::int64_t now_s, const std::optional<Quote> &q) {
        if (halted_)
            return;
        if (!trader_.broker_ready()) {
            on_disconnect(now_s);
            return;
        }
        if (trader_.engine().halted())
            return halt("engine halted: " + trader_.engine().halt_reason());

        const double pos = trader_.position();
        if (phase_ == Phase::Entering)
            return tick_entering(now_s, q, pos);
        if (phase_ == Phase::Open) {
            if (rules_.oca_pair)
                return tick_open_oca(now_s, q, pos);
            return tick_open(now_s, q, pos);
        }
        if (phase_ == Phase::Exiting)
            return tick_exiting(now_s, pos);
    }

  private:
    static constexpr double kEps = 1e-9;

    bool working(ExecStatus s) const {
        return s == ExecStatus::Submitting || s == ExecStatus::Acknowledged ||
               s == ExecStatus::PartiallyFilled;
    }

    std::optional<ExecOrder> order(const std::string &key) const {
        if (key.empty())
            return std::nullopt;
        return trader_.engine().find(key);
    }

    // A cancel in flight still leaves the order at the broker: it counts as working until the
    // broker confirms, so nothing is placed on top of it.
    bool stop_working() const {
        const auto o = order(stop_key_);
        return o && (working(o->status) || o->status == ExecStatus::CancelPending);
    }

    bool target_working() const {
        const auto o = order(target_key_);
        return o && (working(o->status) || o->status == ExecStatus::CancelPending);
    }

    bool any_exit_working() const {
        for (const auto &o : trader_.engine().orders()) {
            if (o.order.client_key.find(":exit") == std::string::npos)
                continue;
            if (working(o.status) || o.status == ExecStatus::CancelPending)
                return true;
        }
        return false;
    }

    bool sign_ok(double pos) const {
        return (entry_side_ == Side::Buy && pos > kEps) || (entry_side_ == Side::Sell && pos < -kEps);
    }

    double stop_price() const {
        return entry_price_ + (entry_side_ == Side::Buy ? -1 : 1) * rules_.stop_points;
    }
    double target_price() const {
        return entry_price_ +
               (entry_side_ == Side::Buy ? 1 : -1) * rules_.stop_points * rules_.target_r;
    }

    void tick_entering(std::int64_t now_s, const std::optional<Quote> &q, double pos) {
        const auto o = order(entry_key_);
        if (!o)
            return halt("entry order missing from the journal");
        const bool done = o->status == ExecStatus::Filled || o->status == ExecStatus::Rejected ||
                          o->status == ExecStatus::Cancelled;
        if (std::abs(o->avg_price) > 0)
            entry_price_ = o->avg_price; // a partial fill already tells us the entry price
        // A fill that arrives while the entry is still working is protected at once: the stop
        // is placed for the filled quantity, then resized when the rest fills. Waiting for the
        // entry to be terminal would leave a partially filled position unprotected.
        if (pending_ == Pending::Protect) {
            if (stop_working())
                return;
            pending_ = Pending::None;
            if (std::abs(pos) > kEps)
                place_stop(now_s, q, pos);
            if (halted_ || phase_ == Phase::Halted)
                return;
        }
        if (!done && now_s - entry_sent_ >= rules_.entry_timeout_s) {
            request_cancel(entry_key_, now_s);
            emit("ENTRY_CANCEL_REQUESTED", now_s, entry_key_);
            return;
        }
        if (!done) {
            if (pending_ == Pending::None) {
                const auto so = order(stop_key_);
                if (stop_working() && so && so->order.quantity < std::abs(pos) - 1e-9) {
                    pending_ = Pending::Protect;
                    request_cancel(stop_key_, now_s);
                    emit("STOP_CANCEL_FOR_RESIZE", now_s, stop_key_);
                    return;
                }
                if (std::abs(pos) > kEps && !any_exit_working())
                    place_stop(now_s, q, pos);
            }
            return;
        }
        if (o->status == ExecStatus::Rejected) {
            phase_ = Phase::Flat;
            note_ = "entry rejected";
            return;
        }
        if (std::abs(pos) < kEps) {
            phase_ = Phase::Flat;
            note_ = "entry closed without a position";
            return;
        }
        if (std::abs(o->avg_price) > 0)
            entry_price_ = o->avg_price;
        if (!sign_ok(pos))
            return halt("position sign does not match the entry");
        phase_ = Phase::Open;
        note_ = stop_key_.empty() ? "open, placing the broker stop" : "open, resizing the broker stop";
        // Act on the new phase in the same tick: a short stop must start being resized now, not
        // one tick later.
        if (rules_.oca_pair)
            tick_open_oca(now_s, q, pos);
        else
            tick_open(now_s, q, pos);
    }

    // Resolve a pending replacement once the stop is no longer working. Returns true when
    // something was sent or the position turned out to be closed.
    bool resolve_pending(std::int64_t now_s, const std::optional<Quote> &q) {
        const Pending what = pending_;
        pending_ = Pending::None;
        const double pos = trader_.position();
        if (std::abs(pos) < kEps) {
            phase_ = Phase::Flat;
            stop_key_.clear();
            note_ = "stop filled while replacing it";
            return true;
        }
        if (what == Pending::Target) {
            send_exit("target", OrderType::Limit, target_price(), std::abs(pos), now_s, q);
            return true;
        }
        if (what == Pending::Protect) {
            place_stop(now_s, q, pos);
            return true;
        }
        send_exit(exit_retries_ > 0 ? "flatten-retry" : "flatten", OrderType::Market, 0, std::abs(pos),
                  now_s, q);
        return true;
    }

    void tick_open(std::int64_t now_s, const std::optional<Quote> &q, double pos) {
        if (std::abs(pos) < kEps) {
            phase_ = Phase::Flat;
            pending_ = Pending::None;
            stop_key_.clear();
            note_ = "flat";
            return;
        }
        if (!sign_ok(pos))
            return halt("position reversed while open");

        if (pending_ != Pending::None && !stop_working())
            return resolve_pending(now_s, q), void();

        // More of the position than the resting stop covers (a second entry fill, or a recovered
        // position): replace the stop with one sized to the whole position.
        if (pending_ == Pending::None && stop_working()) {
            const auto so = order(stop_key_);
            if (so && so->order.quantity < std::abs(pos) - 1e-9) {
                pending_ = Pending::Protect;
                request_cancel(stop_key_, now_s);
                emit("STOP_CANCEL_FOR_RESIZE", now_s, stop_key_);
                return;
            }
        }

        const bool at_deadline = now_s >= deadline_ || now_s >= close_ - 60;
        if (at_deadline) {
            if (pending_ != Pending::Flatten) {
                pending_ = Pending::Flatten;
                if (stop_working()) {
                    request_cancel(stop_key_, now_s);
                    emit("STOP_CANCEL_FOR_FLATTEN", now_s, stop_key_);
                    return;
                }
                return resolve_pending(now_s, q), void();
            }
            if (stop_working()) {
                // Re-issue the cancel: the first one may not have reached the broker.
                request_cancel(stop_key_, now_s);
                return;
            }
            return resolve_pending(now_s, q), void();
        }

        if (pending_ != Pending::None)
            return; // waiting for the stop to become terminal

        // Target is runner-managed: cancel the stop first, replace only when it is terminal.
        if (q && q->source == PriceSource::Live && now_s - q->received_utc <= cfg_.stale_cutoff_s) {
            const bool touched = entry_side_ == Side::Buy ? (q->bid > 0 && q->bid >= target_price())
                                                          : (q->ask > 0 && q->ask <= target_price());
            if (touched) {
                pending_ = Pending::Target;
                if (stop_working()) {
                    request_cancel(stop_key_, now_s);
                    emit("STOP_CANCEL_FOR_TARGET", now_s, stop_key_);
                    return;
                }
                return resolve_pending(now_s, q), void();
            }
        }

        // Protection: one resting stop at the broker while the position is open.
        if (!stop_working()) {
            const auto so = order(stop_key_);
            if (so && (so->status == ExecStatus::Rejected || so->status == ExecStatus::Cancelled))
                return halt("protective stop is no longer working");
            if (any_exit_working())
                return;
            place_stop(now_s, q, pos);
        }
    }

    // A cancel is a modification of a broker order. It is refused when the configuration is
    // disarmed or the broker session is read-only; the runner halts instead of proceeding.
    void request_cancel(const std::string &key, std::int64_t now_s) {
        if (!trader_.armed()) {
            emit("CANCEL_REFUSED", now_s, key);
            halt("cancel refused: runner is disarmed");
            return;
        }
        if (trader_.broker_read_only()) {
            emit("CANCEL_REFUSED", now_s, key);
            halt("cancel refused: broker is read-only");
            return;
        }
        trader_.engine().cancel(key, now_s);
    }

    void cancel_exits(std::int64_t now_s) {
        for (const std::string &k : {stop_key_, target_key_}) {
            const auto o = order(k);
            if (o && working(o->status)) {
                request_cancel(k, now_s);
                emit("EXIT_CANCEL_REQUESTED", now_s, k);
            }
        }
    }

    void place_target(std::int64_t now_s, const std::optional<Quote> &q, double pos) {
        Signal target;
        target.arm = "mnq";
        target.session = session_;
        target.side = entry_side_ == Side::Buy ? Side::Sell : Side::Buy;
        target.tag = target_attempts_ == 0 ? "exit-target"
                                           : "exit-target-r" + std::to_string(target_attempts_ + 1);
        target.type = OrderType::Limit;
        target.limit_price = target_price();
        target.oca_group = oca_group_;
        PriceMark mark{target_price(), q ? q->source : PriceSource::Operator,
                       q ? q->received_utc : now_s};
        std::string why;
        if (trader_.submit_reduce(target, std::abs(pos), mark, now_s, why) == ExecResult::Submitted) {
            target_key_ = target.client_key();
            ++target_attempts_;
            note_ = "broker target working";
            emit("TARGET_SENT", now_s, target_key_);
        } else if (std::abs(trader_.position()) < kEps) {
            phase_ = Phase::Flat;
        } else {
            halt("target refused: " + why);
        }
    }

    // OCA mode: stop and target rest together at the broker (ocaType 1). When one executes the
    // broker cancels the other; the runner only replaces what is missing and flattens at the
    // deadline after cancelling both.
    void tick_open_oca(std::int64_t now_s, const std::optional<Quote> &q, double pos) {
        if (std::abs(pos) < kEps) {
            if (any_exit_working()) {
                cancel_exits(now_s);
                return;
            }
            phase_ = Phase::Flat;
            pending_ = Pending::None;
            stop_key_.clear();
            target_key_.clear();
            note_ = "flat";
            return;
        }
        if (!sign_ok(pos))
            return halt("position reversed while open");

        if (pending_ == Pending::Flatten) {
            if (any_exit_working()) {
                cancel_exits(now_s);
                return;
            }
            pending_ = Pending::None;
            return send_exit("flatten", OrderType::Market, 0, std::abs(pos), now_s, q);
        }
        if (now_s >= deadline_ || now_s >= close_ - 60) {
            pending_ = Pending::Flatten;
            cancel_exits(now_s);
            return;
        }
        if (pending_ == Pending::Protect) {
            if (any_exit_working())
                return; // wait for both cancels to land
            pending_ = Pending::None;
            place_stop(now_s, q, pos);
            if (!halted_)
                place_target(now_s, q, pos);
            return;
        }
        const auto so = order(stop_key_);
        if (stop_working() && so && so->order.quantity < std::abs(pos) - 1e-9) {
            pending_ = Pending::Protect;
            cancel_exits(now_s);
            emit("STOP_CANCEL_FOR_RESIZE", now_s, stop_key_);
            return;
        }
        if (!stop_working()) {
            if (so && so->status == ExecStatus::Rejected)
                return halt("protective stop rejected");
            const auto to = order(target_key_);
            const bool target_executed =
                to && (to->filled > 1e-9 || to->status == ExecStatus::PartiallyFilled);
            if (so && so->status == ExecStatus::Cancelled && !target_executed)
                return halt("protective stop cancelled with no target execution");
            place_stop(now_s, q, pos);
            return;
        }
        if (!target_working()) {
            const auto to = order(target_key_);
            if (to && to->status == ExecStatus::Rejected)
                return halt("target rejected with the stop still resting");
            place_target(now_s, q, pos);
        }
    }

    void tick_exiting(std::int64_t now_s, double pos) {
        if (std::abs(pos) < kEps) {
            phase_ = Phase::Flat;
            stop_key_.clear();
            note_ = "flat";
            return;
        }
        if (!sign_ok(pos))
            return halt("position reversed during the exit");
        const auto o = order(exit_key_);
        if (o && working(o->status))
            return;
        if (o && o->status == ExecStatus::Rejected) {
            if (exit_kind_ == "flatten" && exit_retries_ < 1) {
                ++exit_retries_;
                phase_ = Phase::Open;
                pending_ = Pending::Flatten;
                stop_key_.clear();
                return;
            }
            return halt("exit order rejected with a position still open");
        }
        if (o && (o->status == ExecStatus::Cancelled || o->status == ExecStatus::Filled)) {
            if (std::abs(pos) < kEps) {
                phase_ = Phase::Flat;
                return;
            }
            return halt("exit cancelled with a position still open");
        }
        (void)now_s;
    }

    // Any order the journal cannot settle is an operator matter: never resent, never replaced.
    std::string unresolved_problem() const {
        for (const auto &o : trader_.engine().orders()) {
            if (o.status == ExecStatus::Quarantined || o.status == ExecStatus::Submitting ||
                o.status == ExecStatus::Intent)
                return "order " + o.order.client_key + " is " + to_string(o.status) +
                       " after reconciliation; not resent or replaced";
        }
        return {};
    }

    // Every order the broker shows working must be the journaled order, unchanged: same
    // contract, type, side, quantity, prices and OCA group. Anything else is not ours to
    // manage and is treated as a reconciliation failure.
    std::string verify_open_orders(const BrokerSnapshot &snapshot) const {
        for (const auto &s : snapshot.open_orders) {
            const auto jo = trader_.engine().find(s.order.client_key);
            if (!jo)
                return "open order " + s.order.client_key + " is not in the journal";
            if (s.order.ticker != jo->order.ticker)
                return "open order " + s.order.client_key +
                       " is for a different contract than the journal";
            if (s.order.type != jo->order.type)
                return "open order " + s.order.client_key + " has a different type than the journal";
            if (s.order.side != jo->order.side)
                return "open order " + s.order.client_key + " has a different side than the journal";
            if (std::abs(s.order.quantity - jo->order.quantity) > 1e-9)
                return "open order " + s.order.client_key +
                       " has a different quantity than the journal";
            if (s.order.oca_group != jo->order.oca_group)
                return "open order " + s.order.client_key +
                       " has a different OCA group than the journal";
            if (jo->order.type == OrderType::Stop) {
                if (!jo->order.stop_price)
                    return "journaled stop " + s.order.client_key + " has no stop price";
                if (!s.order.stop_price)
                    return "open order " + s.order.client_key + " has no stop price";
                if (std::abs(*s.order.stop_price - *jo->order.stop_price) > 1e-9)
                    return "open order " + s.order.client_key +
                           " has a different stop price than the journal";
            }
            if (jo->order.type == OrderType::Limit) {
                if (!jo->order.limit_price)
                    return "journaled order " + s.order.client_key + " has no limit price";
                if (!s.order.limit_price)
                    return "open order " + s.order.client_key + " has no limit price";
                if (std::abs(*s.order.limit_price - *jo->order.limit_price) > 1e-9)
                    return "open order " + s.order.client_key +
                           " has a different limit price than the journal";
            }
        }
        return {};
    }

    // Rebuild the runner's view from the reconciled journal. Returns an empty string on success
    // or the reason protection cannot be verified. The only order this may ever send is a
    // protective stop for a position whose entry filled while the process was disconnected and
    // for which the journal has no stop at all; an existing stop that is not working HALTS.
    std::string adopt_and_verify(std::int64_t now_s, const std::optional<Quote> &q) {
        const double pos = trader_.position();
        const auto &orders = trader_.engine().orders();
        stop_attempts_ = 0;
        target_attempts_ = 0;
        std::string entry_working, stop_working_key, target_working_key;
        for (const auto &o : orders) {
            const std::string &k = o.order.client_key;
            if (k.find(":exit-stop") != std::string::npos)
                ++stop_attempts_;
            if (k.find(":exit-target") != std::string::npos)
                ++target_attempts_;
            if (!working(o.status))
                continue;
            if (k.find(":entry") != std::string::npos) {
                if (!entry_working.empty())
                    return "two working entry orders";
                entry_working = k;
            } else if (k.find(":exit-stop") != std::string::npos) {
                if (!stop_working_key.empty())
                    return "two working protective stops";
                stop_working_key = k;
            } else if (k.find(":exit-target") != std::string::npos) {
                if (!target_working_key.empty())
                    return "two working targets";
                target_working_key = k;
            } else {
                return "unrecognised working order " + k + " after reconciliation";
            }
        }
        stop_key_.clear();
        target_key_.clear();
        entry_key_.clear();
        pending_ = Pending::None;
        note_.clear();

        if (std::abs(pos) < kEps) {
            if (!entry_working.empty()) {
                const auto eo = order(entry_working);
                entry_key_ = entry_working;
                entry_side_ = eo->order.side;
                entry_sent_ = now_s; // the first-send time is not journaled; timeout restarts
                phase_ = Phase::Entering;
                note_ = "recovered with the entry still working";
                return {};
            }
            if (!stop_working_key.empty() || !target_working_key.empty())
                return "a working exit order exists with no position";
            phase_ = Phase::Flat;
            note_ = "recovered flat";
            return {};
        }
        const double avg = trader_.engine().average_price(1);
        if (!(avg > 0))
            return "open position without a recorded entry price";
        entry_side_ = pos > 0 ? Side::Buy : Side::Sell;
        entry_price_ = avg;
        if (!entry_working.empty()) {
            const auto eo = order(entry_working);
            if ((entry_side_ == Side::Buy) != (eo->order.side == Side::Buy))
                return "the working entry side does not match the position";
            entry_key_ = entry_working;
            entry_sent_ = now_s;
            phase_ = Phase::Entering;
            note_ = "recovered with a partially filled entry still working";
        } else {
            phase_ = Phase::Open;
        }
        if (!stop_working_key.empty()) {
            const auto so = order(stop_working_key);
            if (so->order.ticker != 1)
                return "the working protective stop is for a different contract";
            if (so->order.type != OrderType::Stop)
                return "the working protective order is not a stop order";
            if ((pos > 0) == (so->order.side == Side::Buy))
                return "the protective stop is on the same side as the position";
            // Remaining quantity after partial fills must cover the FULL position: a stop for
            // less leaves the excess unprotected, a stop for more could reverse it.
            const double remaining = so->order.quantity - so->filled;
            if (remaining > std::abs(pos) + 1e-9)
                return "the protective stop is larger than the position and could reverse it";
            if (remaining < std::abs(pos) - 1e-9)
                return "the protective stop covers only " + std::to_string(remaining) + " of the " +
                       std::to_string(std::abs(pos)) +
                       " position; protection is incomplete and nothing was replaced";
            stop_key_ = stop_working_key;
        } else {
            for (const auto &o : orders) {
                if (o.order.client_key.find(":exit-stop") != std::string::npos)
                    return "protective stop " + o.order.client_key + " is " + to_string(o.status) +
                           "; the position is not protected";
            }
            // A position with no stop in the journal exists because its entry filled while this
            // process was away. Protecting it is the one order recovery may send, and only when
            // the configuration is armed and the broker session is allowed to submit.
            if (!trader_.armed())
                return "the position has no protective stop and the runner is disarmed; no order "
                       "was sent";
            if (trader_.broker_read_only())
                return "the position has no protective stop and the broker session is read-only; "
                       "no order was sent";
            place_stop(now_s, q, pos);
            if (stop_key_.empty())
                return "could not establish a protective stop after recovery" +
                       (last_place_stop_error_.empty() ? std::string{}
                                                       : ": " + last_place_stop_error_);
        }
        if (!target_working_key.empty()) {
            const auto to = order(target_working_key);
            if (to->order.type != OrderType::Limit)
                return "the working target is not a limit order";
            if ((pos > 0) == (to->order.side == Side::Buy))
                return "the target is on the same side as the position";
            if (to->order.quantity - to->filled > std::abs(pos) + 1e-9)
                return "the target is larger than the position and could reverse it";
            target_key_ = target_working_key;
        }
        if (rules_.oca_pair && !stop_key_.empty() && !target_key_.empty()) {
            const auto so = order(stop_key_);
            const auto to = order(target_key_);
            if (so->order.oca_group.empty() ||
                so->order.oca_group != to->order.oca_group)
                return "the stop and target are not in one OCA group";
        }
        if (note_.empty())
            note_ = "recovered with a working stop";
        return {};
    }

    void on_disconnect(std::int64_t now_s) {
        if (disconnected_)
            return;
        disconnected_ = true;
        reconnect_pending_ = true;
        halted_ = true;
        halt_reason_ = "broker not ready: disconnected; awaiting reconnect reconciliation";
        phase_ = Phase::Halted;
        note_ = halt_reason_;
        pending_ = Pending::None;
        // A transport loss is not an operator kill: no kill file, so a clean reconnect can
        // resume. A failed reconciliation below does engage it and writes an alert.
        emit("DISCONNECTED", now_s, "");
    }

    bool fail_recovery(const std::string &why) {
        recovery_failed_ = true;
        halted_ = true;
        halt_reason_ = "recovery failed: " + why;
        phase_ = Phase::Halted;
        note_ = halt_reason_;
        engage_kill_switch(cfg_.kill_file, "runner " + halt_reason_);
        if (!audit_.empty()) {
            std::ofstream f(audit_, std::ios::app);
            f << "{\"event\":\"RECOVERY_FAILED\",\"session\":\"" << session_
              << "\",\"reason\":\"" << why << "\"}\n";
        }
        return false;
    }

    void place_stop(std::int64_t now_s, const std::optional<Quote> &q, double pos) {
        last_place_stop_error_.clear();
        Signal stop;
        stop.arm = "mnq";
        stop.session = session_;
        stop.side = entry_side_ == Side::Buy ? Side::Sell : Side::Buy;
        // A second stop after one was rejected/cancelled needs its own key; the journal refuses
        // to reuse the first one, and reusing it would hide the failure.
        stop.tag = stop_attempts_ == 0 ? "exit-stop" : "exit-stop-r" + std::to_string(stop_attempts_ + 1);
        stop.type = OrderType::Stop;
        stop.stop_price = stop_price();
        if (rules_.oca_pair)
            stop.oca_group = oca_group_;
        const double ref = q ? (stop.side == Side::Buy ? q->ask : q->bid) : 0.0;
        PriceMark mark{ref > 0 ? ref : entry_price_, q ? q->source : PriceSource::Operator,
                       q ? q->received_utc : now_s};
        std::string why;
        if (trader_.submit_reduce(stop, std::abs(pos), mark, now_s, why) == ExecResult::Submitted) {
            stop_key_ = stop.client_key();
            ++stop_attempts_;
            note_ = "broker stop working";
            emit("STOP_SENT", now_s, stop_key_);
        } else {
            last_place_stop_error_ = why.empty() ? "submission refused" : why;
            if (std::abs(trader_.position()) < kEps) {
                phase_ = Phase::Flat;
                return;
            }
            halt("protective stop refused: " + why);
        }
    }

    void send_exit(const std::string &tag, OrderType type, double limit, double qty, std::int64_t now_s,
                   const std::optional<Quote> &q) {
        if (any_exit_working())
            return;
        Signal exit;
        exit.arm = "mnq";
        exit.session = session_;
        exit.side = entry_side_ == Side::Buy ? Side::Sell : Side::Buy;
        exit.tag = "exit-" + tag;
        exit.type = type;
        if (type == OrderType::Limit)
            exit.limit_price = limit;
        const double ref = q ? (exit.side == Side::Buy ? q->ask : q->bid) : entry_price_;
        PriceMark mark{type == OrderType::Limit ? limit : (ref > 0 ? ref : entry_price_),
                       q ? q->source : PriceSource::Operator, q ? q->received_utc : now_s};
        std::string why;
        const double now_pos = trader_.position();
        if (std::abs(now_pos) < kEps) {
            phase_ = Phase::Flat;
            return;
        }
        const double send_qty = std::min(qty, std::abs(now_pos));
        if (trader_.submit_reduce(exit, send_qty, mark, now_s, why) == ExecResult::Submitted) {
            exit_key_ = exit.client_key();
            exit_kind_ = tag;
            phase_ = Phase::Exiting;
            note_ = tag;
            emit("EXIT_SENT", now_s, exit_key_);
        } else {
            emit("EXIT_REFUSED", now_s, exit.client_key());
            halt(tag + " refused: " + why);
        }
    }

    void skip(const Signal &sig, std::int64_t now_s, const std::string &why) {
        note_ = why;
        std::ofstream f(audit_, std::ios::app);
        f << "{\"event\":\"ENTRY_SKIPPED\",\"utc\":" << now_s << ",\"arm\":\"" << sig.arm
          << "\",\"session\":\"" << sig.session << "\",\"reason\":\"" << why << "\"}\n";
    }

    void emit(const std::string &kind, std::int64_t now_s, const std::string &key) {
        std::ofstream f(audit_, std::ios::app);
        f << "{\"event\":\"" << kind << "\",\"utc\":" << now_s << ",\"session\":\"" << session_
          << "\",\"client_key\":\"" << key << "\"}\n";
    }

    void halt(const std::string &why) {
        halted_ = true;
        halt_reason_ = why;
        phase_ = Phase::Halted;
        note_ = why;
        engage_kill_switch(cfg_.kill_file, "runner halted: " + why);
        if (!audit_.empty()) {
            std::ofstream f(audit_, std::ios::app);
            f << "{\"event\":\"HALT\",\"session\":\"" << session_ << "\",\"reason\":\"" << why << "\"}\n";
        }
    }

    PaperTrader &trader_;
    TrialConfig cfg_;
    RunnerRules rules_;
    std::string session_;
    std::int64_t deadline_{}, close_{};
    std::string audit_;
    Phase phase_{Phase::Flat};
    Pending pending_{Pending::None};
    bool halted_{false};
    bool disconnected_{false};
    bool reconnect_pending_{false};
    bool recovery_failed_{false};
    std::string last_place_stop_error_;
    std::string halt_reason_, note_;
    std::string entry_key_, stop_key_, target_key_, exit_key_, exit_kind_;
    std::string oca_group_;
    Side entry_side_{Side::Buy};
    double entry_price_{};
    std::int64_t entry_sent_{};
    int exit_retries_{};
    int stop_attempts_{};
    int target_attempts_{};
};

} // namespace algo::paper

