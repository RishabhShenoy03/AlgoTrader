#pragma once
#include "Bar.hpp"
#include "Fill.hpp"
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace algo {

// Broker-side description of a held contract. The adapter fills what it can; reconciliation
// refuses to trust a position whose metadata it cannot compare with the approved baseline.
struct PositionMeta {
    long con_id{};
    std::string sec_type, symbol, exchange, currency;
    double multiplier{};
};

struct BrokerSnapshot {
    std::string account;
    std::string currency;
    double cash{};
    std::unordered_map<std::uint64_t, double> positions;
    // Positions the adapter cannot map to this run's catalogue. They are never dropped
    // silently: reconciliation must fail closed on them rather than believe a flat account.
    std::unordered_map<long, double> unknown_positions;
    // Per-ticker contract metadata as the broker reported it (best effort per adapter).
    std::unordered_map<std::uint64_t, PositionMeta> position_meta;
    std::vector<OrderState> open_orders;
    std::vector<Fill> executions;
    // True only after the adapter's execution request ended (IBKR execDetailsEnd). An
    // execution list that is merely empty is not evidence that nothing filled: an outage
    // that outran the broker's execution history would look exactly like a quiet day.
    bool executions_complete{};
    bool complete{}; // True only after all snapshot end markers arrive.
};
struct BrokerCallbacks {
    std::function<void(const OrderUpdate &)> on_order;
    std::function<void(const Fill &)> on_fill;
    std::function<void(const Commission &)> on_commission;
    std::function<void(const BrokerSnapshot &)> on_snapshot;
    std::function<void(const Bar &)> on_bar;
    std::function<void(const std::string &)> on_error;
    // Informational broker messages; these do not halt the session.
    std::function<void(const std::string &)> on_notice;
};

class Broker {
  public:
    virtual ~Broker() = default;
    // Begin connection; readiness requires completed synchronization.
    virtual void connect() = 0;
    // Stop callbacks and join owned threads before destruction.
    virtual void disconnect() = 0;
    // False until account, open orders and executions have reconciled.
    virtual bool ready() const = 0;
    // True for a session that must never submit, modify or cancel anything (e.g. the read-only
    // IBKR adapter). Recovery checks this before it attempts to place a protective order.
    virtual bool read_only() const { return false; }
    // Send an order; success here does not mean a fill.
    virtual void submit(const Order &order) = 0;
    // Request cancellation; await broker acknowledgement.
    virtual void cancel(OrderId id) = 0;
    // Request cash, positions and open orders; only complete snapshots may enable trading.
    virtual void request_snapshot() = 0;
    // Dispatch queued callbacks on the application thread.
    virtual void poll() = 0;
    // Install callbacks before connecting; callbacks must not outlive owners.
    virtual void set_callbacks(BrokerCallbacks callbacks) = 0;
    // Re-attach a durable order to the broker's own id after a restart, so fills and
    // status updates can be attributed again. Recovery only; an adapter that cannot do it
    // leaves the default no-op, and reconciliation then fails closed instead of guessing.
    virtual void adopt(OrderId, const std::string &) {}
};
} // namespace algo
