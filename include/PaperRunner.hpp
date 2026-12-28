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

    // After a restart and a clean reconcile: adopt the open position and its average price.
    // A stop the broker still reports working is recognised from the journal, not duplicated.
    void recover(std::int64_t now_s) {
        const double pos = trader_.position();
        stop_key_.clear();
        target_key_.clear();
        for (const auto &o : trader_.engine().orders()) {
            const std::string &k = o.order.client_key;
            if (k.find(":exit-stop") != std::string::npos && working(o.status))
                stop_key_ = k;
            if (k.find(":exit-target") != std::string::npos && working(o.status))
                target_key_ = k;
        }
        if (std::abs(pos) < 1e-9) {
            phase_ = Phase::Flat;
            return;
        }
        const double avg = trader_.engine().average_price(1);
        if (!(avg > 0))
            return halt("open position without a recorded entry price");
        entry_side_ = pos > 0 ? Side::Buy : Side::Sell;
        entry_price_ = avg;
        phase_ = Phase::Open;
        note_ = stop_key_.empty() ? "recovered, stop not working" : "recovered with a working stop";
        (void)now_s;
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
        if (!trader_.broker_ready())
            return halt("broker not ready");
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
            trader_.engine().cancel(entry_key_, now_s);
            emit("ENTRY_CANCEL_REQUESTED", now_s, entry_key_);
            return;
        }
        if (!done) {
            if (pending_ == Pending::None) {
                const auto so = order(stop_key_);
                if (stop_working() && so && so->order.quantity < std::abs(pos) - 1e-9) {
                    pending_ = Pending::Protect;
                    trader_.engine().cancel(stop_key_, now_s);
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
                trader_.engine().cancel(stop_key_, now_s);
                emit("STOP_CANCEL_FOR_RESIZE", now_s, stop_key_);
                return;
            }
        }

        const bool at_deadline = now_s >= deadline_ || now_s >= close_ - 60;
        if (at_deadline) {
            if (pending_ != Pending::Flatten) {
                pending_ = Pending::Flatten;
                if (stop_working()) {
                    trader_.engine().cancel(stop_key_, now_s);
                    emit("STOP_CANCEL_FOR_FLATTEN", now_s, stop_key_);
                    return;
                }
                return resolve_pending(now_s, q), void();
            }
            if (stop_working()) {
                // Re-issue the cancel: the first one may not have reached the broker.
                trader_.engine().cancel(stop_key_, now_s);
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
                    trader_.engine().cancel(stop_key_, now_s);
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

    void cancel_exits(std::int64_t now_s) {
        for (const std::string &k : {stop_key_, target_key_}) {
            const auto o = order(k);
            if (o && working(o->status)) {
                trader_.engine().cancel(k, now_s);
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

    void place_stop(std::int64_t now_s, const std::optional<Quote> &q, double pos) {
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
