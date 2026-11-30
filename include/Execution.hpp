#pragma once
#include "Broker.hpp"
#include "EventJournal.hpp"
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
    std::string note;
};

struct ExecLimits {
    std::vector<std::string> allowed_accounts; // exact paper account ids; empty = refuse all
    double max_order_notional{250000};
    double max_position_contracts{0};          // 0 disables; per-instrument signed size
    double max_gross_notional{0};              // 0 disables; sum of |position| x average price x multiplier
    int max_outstanding_orders{2};
    double max_daily_realized_loss{0};         // 0 disables; positive magnitude in account currency
    int ack_timeout_s{30};
    int cancel_timeout_s{30};
};

enum class ExecResult { Submitted, Duplicate, Blocked, Failed };
std::string to_string(ExecResult result);

// Fail-closed paper gate: the account must be an exact member of the allowlist *and*
// carry the paper prefix. An allowlist entry that is not a paper id is a configuration
// error, never a licence to trade live.
void require_paper_account(const std::string &account, const std::vector<std::string> &allowed);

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

    ExecResult submit(Order intent, double price, bool price_fresh, std::int64_t now_s);
    void cancel(const std::string &client_key, std::int64_t now_s);

    // Broker callback adapters.
    void on_update(const OrderUpdate &update, std::int64_t now_s);
    void on_fill(const Fill &fill, std::int64_t now_s);
    void on_commission(const Commission &commission);

    // Compares the journal with a complete broker snapshot. Throws and halts on an
    // unexplained difference (external order, position that the journal cannot account
    // for). A quarantined order that the broker still shows working is adopted back.
    void reconcile(const BrokerSnapshot &snapshot, std::int64_t now_s);

    // Ages acknowledgements and cancellations; anything overdue is quarantined.
    void tick(std::int64_t now_s);

    void kill(std::string reason);
    void resume();

    const std::string &account() const noexcept { return account_; }
    bool halted() const noexcept { return halted_; }
    const std::string &halt_reason() const noexcept { return halt_reason_; }
    // Why the last submit() was refused. Empty when it was accepted or duplicated.
    const std::string &block_reason() const noexcept { return block_reason_; }
    // True when nothing is unacknowledged, unquarantined or lost.
    bool healthy() const;
    std::vector<ExecOrder> orders() const;
    std::vector<ExecOrder> unresolved() const;
    std::optional<ExecOrder> find(const std::string &client_key) const;
    // Realised cash flow: signed fill notional (price x quantity x multiplier) minus
    // commissions. Open positions are not marked to market here.
    double realized_pnl(std::uint64_t ticker) const;
    double realized_pnl() const;
    double position(std::uint64_t ticker) const;

  private:
    struct BookPos {
        double quantity{};
        double average{};
        double multiplier{1};
    };
    void apply_fill(const std::uint64_t ticker, Side side, double quantity, double price,
                    double multiplier);
    bool positions_match(const BrokerSnapshot &snapshot) const;
    void journal_exec(const ExecOrder &o, const std::string &type, const std::string &extra = {});
    void replay();
    void set_state(ExecOrder &o, ExecStatus status, std::int64_t now_s, std::string note = {});
    ExecOrder &require(const std::string &client_key);
    bool outstanding_exceeded() const;
    double commission_for(const std::string &exec_id) const;
    void fail_closed(const std::string &reason);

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
    bool opened_{};
    bool halted_{true};
    std::string halt_reason_{"not reconciled"};
    std::string block_reason_;
};

} // namespace algo
