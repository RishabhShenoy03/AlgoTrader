#pragma once
// Receipt-time MNQ paper runner, v1. Disarmed prototype: it only ever acts through
// PaperTrader, which refuses unless armed, and this runner is exercised against the fake broker.
//
// The experiment this encodes is NOT the retrospective breakout-at-level result. Here the
// decision is made when the delayed signal is RECEIVED, and the entry is judged against the
// quote available at that instant: if the quote has moved past the breakout level by more than
// the frozen cap, or is missing, stale, delayed or wide, there is no trade. Entry is a limit at
// the touch, never a market order.
//
// Frozen rules (version 1):
//   entry      : signal received, quote live (market data type 1), age <= stale_cutoff_s,
//                spread <= max_spread_ticks, |ask - level| <= max_entry_points (long) or
//                |bid - level| <= max_entry_points (short). Limit at ask (long) / bid (short).
//   entry wait : if not filled within entry_timeout_s, cancel; any partial fill stands.
//   exit       : stop at entry_price - stop_points (long) / + stop_points (short), target at
//                target_r * stop distance; evaluated on each received quote while flat of exits.
//                Stop exits are market; target exits are limit at the target.
//   flatten    : at the session deadline (15:09 CT or one minute before an early close) any
//                working exit is cancelled, then a market reduce-only order for the whole
//                position is sent; repeated once if rejected, then HALT.
//   concurrency: at most one exit order may be working. A second exit request is refused.
//   sizing     : every exit is sized from the position at the moment of submission and may never
//                exceed it. A position that flips sign, a fill larger than the order, or an
//                unverifiable broker state HALTS the runner and engages the kill switch.
//   kill switch: blocks new entries only; protective exits and flatten still run.
//
// The resting protective order at the broker (a true stop order) is NOT used: OrderType has no
// stop, so the stop is runner-side and depends on quotes being received. That is a real
// protection gap and is documented as such before arming.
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
};

class Runner {
  public:
    enum class Phase { Flat, Entering, Open, Exiting, Halted };

    Runner(PaperTrader &trader, TrialConfig cfg, RunnerRules rules, std::string session,
           std::int64_t deadline_utc, std::int64_t close_utc, std::string audit_path)
        : trader_(trader), cfg_(std::move(cfg)), rules_(rules), session_(std::move(session)),
          deadline_(deadline_utc), close_(close_utc), audit_(std::move(audit_path)) {}

    Phase phase() const { return phase_; }
    bool halted() const { return halted_; }
    const std::string &halt_reason() const { return halt_reason_; }
    const std::string &note() const { return note_; }
    const std::string &exit_tag() const { return exit_tag_; }

    // After a restart and a clean reconcile: adopt an open position and its average price from
    // the journal, so stops and the flatten apply to it. Never guesses a price: a position with
    // no recorded average halts instead.
    void recover(std::int64_t now_s) {
        const double pos = trader_.position();
        if (std::abs(pos) < 1e-9)
            return;
        const double avg = trader_.engine().average_price(1);
        if (!(avg > 0))
            return halt("open position without a recorded entry price");
        entry_side_ = pos > 0 ? Side::Buy : Side::Sell;
        entry_price_ = avg;
        phase_ = Phase::Open;
        note_ = "recovered open position";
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
        std::string why;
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
        if (trader_.submit_qty(order, cfg_.quantity, mark, now_s, why, false) != ExecResult::Submitted) {
            skip(sig, now_s, why.empty() ? "submission refused" : why);
            return false;
        }
        phase_ = Phase::Entering;
        entry_key_ = order.client_key();
        entry_side_ = order.side;
        entry_sent_ = now_s;
        note_ = "entry sent";
        emit("ENTRY_SENT", now_s, order);
        return true;
    }

    // Periodic maintenance. `q` is the latest quote, if any.
    void tick(std::int64_t now_s, const std::optional<Quote> &q) {
        if (halted_)
            return;
        if (!trader_.broker_ready())
            return halt("broker not ready");
        if (trader_.engine().halted())
            return halt("engine halted: " + trader_.engine().halt_reason());

        const double pos = trader_.position();
        if (phase_ == Phase::Entering) {
            const auto o = trader_.engine().find(entry_key_);
            if (!o)
                return halt("entry order missing from the journal");
            const bool done = o->status == ExecStatus::Filled || o->status == ExecStatus::Rejected ||
                              o->status == ExecStatus::Cancelled;
            if (!done && now_s - entry_sent_ >= rules_.entry_timeout_s) {
                trader_.engine().cancel(entry_key_, now_s);
                emit("ENTRY_CANCEL_REQUESTED", now_s, {});
                return;
            }
            if (!done)
                return;
            if (o->status == ExecStatus::Rejected) {
                phase_ = Phase::Flat;
                note_ = "entry rejected";
                return;
            }
            if (std::abs(pos) < 1e-9) {
                phase_ = Phase::Flat;
                note_ = "entry closed without a position";
                return;
            }
            if (std::abs(o->avg_price) > 0)
                entry_price_ = o->avg_price;
            if (!sign_ok(pos))
                return halt("position sign does not match the entry");
            phase_ = Phase::Open;
            note_ = "open";
            return;
        }
        if (phase_ == Phase::Open) {
            if (std::abs(pos) < 1e-9) {
                phase_ = Phase::Flat;
                note_ = "flat";
                return;
            }
            if (!sign_ok(pos))
                return halt("position reversed while open");
            if (working_exit())
                return; // one exit at a time
            const double stop = entry_price_ + (entry_side_ == Side::Buy ? -1 : 1) * rules_.stop_points;
            const double target = entry_price_ +
                                  (entry_side_ == Side::Buy ? 1 : -1) * rules_.stop_points * rules_.target_r;
            const bool at_deadline = now_s >= deadline_ || now_s >= close_ - 60;
            if (at_deadline) {
                return send_exit("flatten", OrderType::Market, 0, pos, now_s, q);
            }
            if (q && q->source == PriceSource::Live && now_s - q->received_utc <= cfg_.stale_cutoff_s) {
                const double adv = entry_side_ == Side::Buy ? q->bid : q->ask;
                const double fav = entry_side_ == Side::Buy ? q->bid : q->ask;
                if (adv > 0 && ((entry_side_ == Side::Buy && adv <= stop) ||
                                (entry_side_ == Side::Sell && adv >= stop)))
                    return send_exit("stop", OrderType::Market, 0, pos, now_s, q);
                if (fav > 0 && ((entry_side_ == Side::Buy && fav >= target) ||
                                (entry_side_ == Side::Sell && fav <= target)))
                    return send_exit("target", OrderType::Limit, target, pos, now_s, q);
            }
            return;
        }
        if (phase_ == Phase::Exiting) {
            if (std::abs(pos) < 1e-9) {
                phase_ = Phase::Flat;
                exit_tag_.clear();
                note_ = "flat";
                return;
            }
            if (!sign_ok(pos))
                return halt("position reversed during the exit");
            const auto o = trader_.engine().find(exit_key_);
            if (o && (o->status == ExecStatus::PartiallyFilled || o->status == ExecStatus::Acknowledged ||
                      o->status == ExecStatus::Submitting))
                return;
            if (o && o->status == ExecStatus::Rejected && exit_retries_ < 1) {
                return retry_exit(now_s, q, pos);
            }
            if (o && (o->status == ExecStatus::Rejected || o->status == ExecStatus::Cancelled))
                return halt("exit order rejected or cancelled with a position still open");
            return;
        }
    }

  private:
    static constexpr double kEps = 1e-9;

    bool sign_ok(double pos) const {
        return (entry_side_ == Side::Buy && pos > kEps) || (entry_side_ == Side::Sell && pos < -kEps);
    }

    bool working_exit() const {
        for (const auto &o : trader_.engine().orders()) {
            if (o.order.client_key.find(":exit") == std::string::npos)
                continue;
            if (o.status == ExecStatus::Submitting || o.status == ExecStatus::Acknowledged ||
                o.status == ExecStatus::PartiallyFilled)
                return true;
        }
        return false;
    }

    void send_exit(const std::string &tag, OrderType type, double limit, double pos, std::int64_t now_s,
                   const std::optional<Quote> &q) {
        if (working_exit())
            return emit("EXIT_REFUSED", now_s, {}), void();
        Signal exit;
        exit.arm = "mnq";
        exit.session = session_;
        exit.side = entry_side_ == Side::Buy ? Side::Sell : Side::Buy;
        exit.tag = "exit-" + tag;
        exit.type = type;
        if (type == OrderType::Limit)
            exit.limit_price = limit;
        // Reference price: the quote if there is one, else the entry price. For a market exit it
        // is a reference for the notional check only; the fill is whatever the broker gives.
        const double ref = q ? (exit.side == Side::Buy ? q->ask : q->bid) : entry_price_;
        PriceMark mark{type == OrderType::Limit ? limit : (ref > 0 ? ref : entry_price_),
                       q ? q->source : PriceSource::Operator, q ? q->received_utc : now_s};
        std::string why;
        const auto r = trader_.submit_reduce(exit, std::abs(pos), mark, now_s, why);
        if (r == ExecResult::Submitted) {
            exit_key_ = exit.client_key();
            exit_tag_ = tag;
            phase_ = Phase::Exiting;
            note_ = tag;
            emit("EXIT_SENT", now_s, exit);
        } else {
            if (tag == "flatten" && exit_retries_ < 1) {
                ++exit_retries_;
                return;
            }
            emit("EXIT_REFUSED", now_s, exit);
        }
    }

    void retry_exit(std::int64_t now_s, const std::optional<Quote> &q, double pos) {
        ++exit_retries_;
        exit_key_.clear();
        phase_ = Phase::Open; // re-enter the exit decision with the position still open
        (void)now_s;
        (void)q;
        (void)pos;
    }

    void skip(const Signal &sig, std::int64_t now_s, const std::string &why) {
        note_ = why;
        std::ofstream f(audit_, std::ios::app);
        f << "{\"event\":\"ENTRY_SKIPPED\",\"utc\":" << now_s << ",\"arm\":\"" << sig.arm
          << "\",\"session\":\"" << sig.session << "\",\"reason\":\"" << why << "\"}\n";
    }

    void emit(const std::string &kind, std::int64_t now_s, const Signal &sig) {
        std::ofstream f(audit_, std::ios::app);
        f << "{\"event\":\"" << kind << "\",\"utc\":" << now_s << ",\"session\":\"" << session_
          << "\",\"client_key\":\"" << sig.client_key() << "\"}\n";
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
    bool halted_{false};
    std::string halt_reason_, note_;
    std::string entry_key_, exit_key_, exit_tag_;
    Side entry_side_{Side::Buy};
    double entry_price_{};
    std::int64_t entry_sent_{};
    int exit_retries_{};
};

} // namespace algo::paper
