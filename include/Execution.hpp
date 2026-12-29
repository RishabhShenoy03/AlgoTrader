#pragma once
#include "Broker.hpp"
#include "EventJournal.hpp"
#include "ExternalBaseline.hpp"
#include "PriceSource.hpp"
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace algo {

// Paper execution lifecycle. Distinct from Broker::OrderStatus because it also carries
// states the broker never reports: a submit whose acknowledgement never arrived, and a
// record whose true state cannot be established after a restart.
enum class ExecStatus {
    Intent,          // risk-approved and journaled, not yet handed to the broker
    Submitting,      // broker.submit() has been called; no acknowledgement yet
    Acknowledged,    // broker confirmed it is working
    PartiallyFilled,
    Filled,
    CancelPending,
    Cancelled,
    Rejected,
    Quarantined      // state unknown: never resubmitted, blocks new orders until resolved
};
std::string to_string(ExecStatus status);
bool is_terminal(ExecStatus status);

struct ExecOrder {
    std::string client_key;          // durable idempotency key, survives restarts
    long broker_order_id{-1};        // broker's id; resets between sessions, never a key
    Order order;
    ExecStatus status{ExecStatus::Intent};
    double filled{};
    double avg_price{};              // quantity-weighted fill price
    double commission{};
    std::int64_t created_s{};
    std::int64_t updated_s{};
    // When the cancel was requested. The cancel budget measures from this instant, not from
    // updated_s: a late fill updates the order without meaning the broker acknowledged us.
    std::int64_t cancel_requested_s{};
    std::string note;
};

struct ExecLimits {
    std::vector<std::string> allowed_accounts; // exact paper account ids; empty = refuse all
    double max_order_notional{250000};
    double max_position_contracts{0};          // 0 disables; per-instrument *managed* signed size
    double max_gross_notional{0};              // 0 disables; strategy-owned exposure only
    double max_account_gross_notional{0};      // 0 disables; strategy + approved external holdings
    int max_outstanding_orders{2};
    double max_daily_realized_loss{0};         // 0 disables; positive magnitude in account currency
    // Require the order's notional to be covered by snapshot cash minus this buffer. Only
    // meaningful for cash-funded instruments (stocks); futures margin is a broker figure
    // this engine does not have, so it must be checked elsewhere.
    bool require_cash_coverage{false};
    double min_cash_buffer{0};
    // A halt (including the kill switch file) stops new risk, never an order that reduces the
    // open position: a halt that trapped a position would be the opposite of a safety control.
    bool allow_reducing_when_halted{true};
    // A reducing order does not need a current quote to be useful; blocking it on staleness
    // would keep a losing position open precisely when the feed is bad.
    bool allow_non_live_price_for_reducing{true};
    // The trial never reverses a position. A fill that flips the sign (e.g. two exits both
    // filling) is booked in full, flagged, and blocks automated orders until acknowledged.
    bool disallow_position_reversal{false};
    // Count an open position's paper loss at the order's mark towards the daily loss limit.
    // Realised-only is the older behaviour: a position that is down but not closed would pass.
    bool include_unrealized_in_daily_loss{false};
    // 0 disables. An old baseline describes holdings that may since have changed hands.
    std::int64_t max_external_baseline_age_s{14 * 86400};
    // Freshness rules for every mark, including the ones in an external baseline.
    PricePolicy price_policy{};
    std::int64_t max_external_mark_age_s{7 * 86400}; // a close older than a week is not a mark
    int ack_timeout_s{30};
    int cancel_timeout_s{30};
};

enum class ExecResult { Submitted, Duplicate, Blocked, Failed };
std::string to_string(ExecResult result);

// Trading day for realised-P&L accounting: the CME trade date of the session containing the
// instant. CME/COMEX/NYMEX sessions run 18:00 ET to 17:00 ET the next day, and the exchange
// books a session opening at 18:00 ET to the *following* calendar day, so 01:00 ET Tuesday
// and 12:38 ET Monday both belong to a trade date equal to their local calendar date, while
// 18:00 ET rolls the counter. The daily-loss limit resets when this key changes, which makes
// it independent of process lifetime.
//
// Throws when the timezone database is unavailable: an accounting boundary that silently
// falls back to UTC would move by an hour twice a year, so callers must fail closed.
std::string trading_day_key(std::int64_t utc_s);

// Appends one "ALERT" line beside a journal file and returns the path it wrote. Every
// uncertain outcome in the smoke tool goes through this, so the evidence format is defined
// in one place (and testable) rather than inline in a tool's main().
std::string append_alert(const std::string &journal_path, std::int64_t now_s,
                         const std::string &masked_account, const std::string &client_key,
                         const std::string &status, double filled, const std::string &halt_reason);

// Fail-closed paper gate: the account must be an exact member of the allowlist *and*
// carry the paper prefix. An allowlist entry that is not a paper id is a configuration
// error, never a licence to trade live.
void require_paper_account(const std::string &account, const std::vector<std::string> &allowed);

// A side-effect-free risk evaluation: the preview can ask exactly what submit() would do
// without journaling an intent or touching the broker.
struct ExecCheck {
    bool allowed{};
    std::string reason;
    double notional{};
    double projected_position{};   // strategy-owned position after this order
    double gross_after{};          // strategy-owned exposure after this order
    double realized_today{};
    double unrealized_at_mark{};   // open position marked at the order's price
    double daily_loss_measure{};   // realised + unrealized when the flag is on, else realised
    std::string trading_day;
    // Account-level view: approved external inventory is never mixed into the strategy's
    // own numbers, but it does consume account capacity.
    bool baseline_loaded{};
    double external_position{};
    double external_notional{};
    double account_gross_after{};
    double cash{};
    bool cash_known{};
    PriceSource price_source{PriceSource::Missing};
    double price_uncertainty{};        // fraction applied to the order's own mark
    // External holdings are widened by their mark's uncertainty before they consume limits,
    // so a day-old close cannot understate the account's exposure.
    double external_notional_bound{};
    std::string external_marks;        // human-readable provenance, e.g. "AAPL close 2d"
};

// Durable, restart-safe paper order lifecycle over any Broker implementation.
//
// Guarantees (see docs/PAPER_EXECUTION.md for the full list and the non-guarantees):
//  * one submission per client_key, ever - a duplicate is refused, never retried;
//  * every state transition is journaled before it is acted on, so a crash cannot
//    leave an order that the journal does not remember;
//  * an order whose state cannot be established is quarantined, and quarantine blocks
//    new submissions until an operator resolves it;
//  * reconciliation compares the journal with the broker and fails closed on any
//    difference it cannot explain.
class ExecutionEngine {
  public:
    // Portfolio-level gate (cash, margin, position size). Returning a reason blocks the
    // order; returning nullopt approves it. Runs after the engine's own checks.
    using RiskGate = std::function<std::optional<std::string>(const Order &)>;

    ExecutionEngine(Broker &broker, EventJournal &journal, ExecLimits limits, std::string account,
                    std::string kill_file = {});
    ExecutionEngine(const ExecutionEngine &) = delete;
    ExecutionEngine &operator=(const ExecutionEngine &) = delete;

    void set_risk_gate(RiskGate gate);
    // Time source for callback timestamps (default: wall clock seconds). Tests pin it.
    using Clock = std::function<std::int64_t()>;
    void set_clock(Clock clock);

    // Opens the journal, replays every record and rebuilds the order book. Any order that
    // was not terminal at the last shutdown is quarantined here: whether its submit
    // reached the broker is unknowable, so it must be reconciled, never resent.
    void open();

    ExecCheck check(const Order &intent, double price, bool price_fresh, std::int64_t now_s) const;
    ExecResult submit(Order intent, double price, bool price_fresh, std::int64_t now_s);
    // Source-aware variants: the only ones that can refuse a stale close or an old
    // operator mark used as if it were a current quote.
    ExecCheck check(const Order &intent, const PriceMark &mark, std::int64_t now_s) const;
    ExecResult submit(Order intent, const PriceMark &mark, std::int64_t now_s);
    void cancel(const std::string &client_key, std::int64_t now_s);

    // Broker callback adapters.
    void on_update(const OrderUpdate &update, std::int64_t now_s);
    void on_fill(const Fill &fill, std::int64_t now_s);
    void on_commission(const Commission &commission);

    // Compares the journal with a complete broker snapshot. Executions the broker reports
    // are booked first (a fill that happened while this process was down is otherwise
    // unknowable), then open orders are adopted and positions compared against
    // managed + approved external. Throws and halts on any difference it cannot explain.
    // Requires snapshot.executions_complete: an empty execution list is not evidence.
    void reconcile(const BrokerSnapshot &snapshot, std::int64_t now_s);

    // Ages acknowledgements and cancellations; anything overdue is quarantined.
    void tick(std::int64_t now_s);

    // Operator-approved external inventory. Must be set before open()/reconcile(); the
    // engine never derives it from broker data, never adopts it, and never trades it.
    void set_external_baseline(ExternalBaseline baseline);
    const std::optional<ExternalBaseline> &external_baseline() const noexcept { return external_; }
    // Approved external quantity and exposure (0 when no baseline).
    double external_position(std::uint64_t ticker) const;
    double external_notional() const;       // at the recorded mark
    double external_notional_bound() const; // widened by each mark's uncertainty
    std::string external_marks() const;
    // Strategy-owned exposure and the account total that includes external holdings.
    double managed_gross() const;
    double account_gross() const;
    double snapshot_cash() const noexcept { return cash_; }
    bool snapshot_cash_known() const noexcept { return cash_known_; }

    void kill(std::string reason);
    void resume();

    const std::string &account() const noexcept { return account_; }
    bool halted() const noexcept { return halted_; }
    // True after an explicit operator kill(): a clean reconcile must not clear that halt.
    bool operator_halt() const noexcept { return operator_halt_; }
    // A broker-reported execution that the order did not allow (overfill) or that reversed the
    // position is booked in full: the ledger matches the broker. It is flagged, and automatic
    // orders stay blocked until an operator acknowledges the reconciliation in person.
    bool reconciliation_required() const noexcept { return reconciliation_required_; }
    const std::string &reconciliation_reason() const noexcept { return reconciliation_reason_; }
    void acknowledge_reconciliation(const std::string &note, std::int64_t now_s);
    const std::string &halt_reason() const noexcept { return halt_reason_; }
    // Why the last submit() was refused. Empty when it was accepted or duplicated.
    const std::string &block_reason() const noexcept { return block_reason_; }
    // True when nothing is unacknowledged, unquarantined or lost.
    bool healthy() const;
    std::vector<ExecOrder> orders() const;
    std::vector<ExecOrder> unresolved() const;
    std::optional<ExecOrder> find(const std::string &client_key) const;
    // Realised P&L since the journal began (weighted-average book, net of commissions).
    // Open positions are not marked to market here.
    double realized_pnl(std::uint64_t ticker) const;
    double realized_pnl() const;
    // Realised P&L for the trading day containing now_s, net of that day's commissions.
    // Rebuilt from the journal during open(), so a restart cannot reset it.
    double realized_today(std::int64_t now_s) const;
    // Open position valued at `price` (weighted-average book). Exits are not projected.
    double unrealized_at(std::uint64_t ticker, double price) const;
    const std::string &trading_day() const noexcept { return current_day_; }
    double position(std::uint64_t ticker) const;
    // Weighted-average entry price of the open position, 0 when flat.
    double average_price(std::uint64_t ticker) const;

  private:
    struct BookPos {
        double quantity{};
        double average{};
        double multiplier{1};
    };
    double apply_fill(std::uint64_t ticker, Side side, double quantity, double price,
                      double multiplier);
    // Books one execution against a journaled order. Shared by live reports and by
    // executions recovered from the broker during reconciliation, so quantity, status,
    // commission attribution and journaling cannot drift between the two paths.
    void book_fill(ExecOrder &o, const Fill &fill, std::int64_t now_s);
    // Which journaled order an execution belongs to: the durable client key the broker
    // echoes, then the journaled broker order id, then the in-session local id.
    std::string key_for_fill(const Fill &fill) const;
    // Applies snapshot.executions to the book before the position comparison, so a fill
    // that happened while the process was down is booked rather than inferred.
    void book_recovered_executions(const BrokerSnapshot &snapshot, std::int64_t now_s);
    void attribute_commission(const std::string &exec_id, double amount);
    void roll_day(std::int64_t now_s);
    void journal_exec(const ExecOrder &o, const std::string &type, const std::string &extra = {});
    void replay();
    void set_state(ExecOrder &o, ExecStatus status, std::int64_t now_s, std::string note = {});
    ExecOrder &require(const std::string &client_key);
    bool outstanding_exceeded() const;
    double commission_for(const std::string &exec_id) const;
    void fail_closed(const std::string &reason);
    void mark_unexpected(const std::string &reason);

    Broker &broker_;
    EventJournal &journal_;
    ExecLimits limits_;
    std::string account_;
    std::string kill_file_;
    RiskGate gate_;
    Clock clock_;

    std::map<std::string, ExecOrder> orders_;      // client_key -> order
    std::map<OrderId, std::string> by_local_id_;   // local order id -> client_key (callback routing)
    std::map<std::string, std::string> by_exec_id_; // execution id -> client_key
    std::map<std::string, double> commissions_;    // execution id -> amount
    std::map<std::uint64_t, BookPos> book_;        // weighted-average book, rebuilt on replay
    std::map<std::uint64_t, double> realized_by_ticker_;
    double commission_total_{};
    // Daily accounting, keyed by trading_day_key(). Rebuilt on replay from fill records.
    std::map<std::string, double> daily_gross_;
    std::map<std::string, double> daily_fees_;
    std::map<std::string, std::int64_t> execution_time_;   // execution id -> fill instant
    std::map<std::string, double> pending_commission_;     // commission seen before its fill
    std::string current_day_;
    std::optional<ExternalBaseline> external_;
    double cash_{};
    bool cash_known_{};
    bool accounting_incomplete_{};
    bool opened_{};
    bool halted_{true};
    bool operator_halt_{false};
    bool reconciliation_required_{false};
    std::string reconciliation_reason_;
    std::string halt_reason_{"not reconciled"};
    std::string block_reason_;
};

} // namespace algo
