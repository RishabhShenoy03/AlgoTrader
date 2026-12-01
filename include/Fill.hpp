#pragma once
#include "Order.hpp"
#include <string>

namespace algo {

struct Fill {
    std::string execution_id; // Deduplicate before changing cash or holdings.
    OrderId order_id{};
    std::uint64_t ticker{};
    Side side{Side::Buy};
    double quantity{};
    double price{};
    std::string executed_at;
    // The durable order reference the broker carries back on an execution (IBKR orderRef),
    // which equals our client_key. Empty for brokers that do not echo it. Recovery matches
    // on this first: broker order ids are not stable across a gateway restart, but the key
    // written into the journal before submission is.
    std::string client_key;
};

// Commissions may arrive after the execution or be corrected later.
struct Commission {
    std::string execution_id;
    double amount{}; // Total commission for this execution, not a delta.
    std::string currency;
};
} // namespace algo
