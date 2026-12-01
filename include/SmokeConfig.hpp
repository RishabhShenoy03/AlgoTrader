#pragma once
// The paper smoke tool's broker configuration, kept in a header so a test can assert the
// armed shape without a gateway.
//
// Why this exists: `IbkrConfig::read_only` and `allow_quotes` are two different questions.
// Armed means "this session may place an order", which clears `read_only`; but `quote()`
// refuses a non-read-only session unless `allow_quotes` is set, and that refusal is the
// correct default - only a caller that must price its own proposed order should lift it.
// The smoke tool is exactly that caller, so it sets the flag explicitly here instead of
// changing the struct default (which would let every order-capable path read market data).
#include "IbkrBroker.hpp"
#include <string>

namespace algo {

inline IbkrConfig paper_smoke_config(const std::string &host, int port, int client_id,
                                     const std::string &account, bool armed,
                                     const std::string &currency, int timeout_seconds) {
    IbkrConfig config{host, port, client_id, account, !armed, currency, timeout_seconds, 30};
    config.allow_quotes = true;
    return config;
}

} // namespace algo
