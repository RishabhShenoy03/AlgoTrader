#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace algo {

enum class AssetClass { Stock, Crypto, Future, Option };
// Single account currency. Prices are quoted per unit; multiplier converts to cash.
struct Instrument {
    std::uint64_t ticker{};
    std::string symbol;
    AssetClass asset_class{AssetClass::Stock};
    std::string currency{"USD"};
    double multiplier{1};
    double lot_size{1};
    double tick_size{0.01};
    double initial_margin{}; // Fixed cash per futures contract; user supplied, not exchange feed.
    std::string expiry;      // YYYY-MM-DD. Orders/holdings on or after expiry are rejected.
    double strike{};
    std::string right; // C/P for options.
    std::string exchange{"SMART"};
    long con_id{}; // IBKR-resolved contract identity; required for IBKR mode.
};
void validate_instrument(const Instrument &instrument);
// Stricter gate for anything that will be sent to a broker. Rejects metadata an order
// depends on when it is missing or inconsistent - a default multiplier of 1 on a future
// turns a $400,000 contract into a $4,000 risk check, so there is no safe fallback.
void require_executable_contract(const Instrument &instrument, const std::string &currency,
                                 const std::string &expected_exchange = "",
                                 double expected_multiplier = 0);
// True when price is a whole number of ticks (with a small tolerance).
bool is_tick_aligned(double price, double tick);
std::vector<Instrument> load_instruments(const std::string &path);
bool valid_timestamp(const std::string &value);
bool valid_quantity(double quantity, double lot);
} // namespace algo
