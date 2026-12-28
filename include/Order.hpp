#pragma once
#include <cstdint>
#include <optional>
#include <string>

namespace algo {

using OrderId = std::uint64_t;
enum class Side { Buy, Sell };
enum class OrderType { Market, Limit, Stop };
enum class OrderStatus {
    PendingSubmit,
    Submitted,
    PartiallyFilled,
    Filled,
    PendingCancel,
    Cancelled,
    Rejected,
    Unknown
};

// Internal ticker IDs must be explicitly resolved to broker contracts.
struct Order {
    OrderId id{};
    std::string client_key; // Durable idempotency key, retained across reconnects.
    std::uint64_t ticker{};
    Side side{Side::Buy};
    OrderType type{OrderType::Market};
    double quantity{};
    std::optional<double> limit_price;
    // Trigger price of a Stop order: the broker holds it and sends a market order when
    // touched. Unlike the runner-side stop, it survives a disconnect of this process.
    std::optional<double> stop_price;
    std::string created_at; // UTC timestamp; replay uses a documented session clock.
    // Contract multiplier for notional and realised-P&L maths. Appended last with a
    // default so existing brace initialisers keep their meaning.
    double multiplier{1.0};
    // Submitted only to reduce an open position. A fill on such an order that opens or
    // reverses a position is a broker-side surprise and is flagged, never accepted quietly.
    bool reduce_only{false};
    // Optional IBKR OCA group. Two orders in one group cancel each other when either fills
    // (ocaType 1). Empty means none. Not journalled: it only matters at submission and the
    // broker reports the surviving order back by its durable client_key.
    std::string oca_group;
};

struct OrderUpdate {
    OrderId order_id{};
    OrderStatus status{OrderStatus::Unknown};
    double filled_quantity{}; // Cumulative; never apply this as an execution.
    double remaining_quantity{};
    std::string reason;
};

struct OrderState {
    Order order;
    OrderStatus status{OrderStatus::PendingSubmit};
    double filled_quantity{};
    double reserved_cash{};
    double reserved_shares{};
};
} // namespace algo
