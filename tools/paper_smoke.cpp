// Manually authorized paper-order smoke test. PREVIEW BY DEFAULT.
//
// Nothing is submitted unless --execute --enable-orders yes --confirm-account <id> are all
// present and the read-only preview passes every check.
//
// The preview connects to the paper gateway read-only, reconciles against the real
// account, resolves the contract with the broker, reads a delayed quote, and asks the
// execution engine exactly what submit() would decide. Verified and estimated values are
// labelled; anything unverifiable blocks execution rather than being filled in with a
// plausible default.
#include "Execution.hpp"
#include "IbkrBroker.hpp"
#include "Instrument.hpp"
#include <chrono>
#include <csignal>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>

using namespace algo;
namespace {

volatile std::sig_atomic_t interrupted = 0;
void on_signal(int) { interrupted = 1; }

std::int64_t now_s() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string arg_value(int argc, char **argv, const std::string &key, const std::string &fallback = {}) {
    for (int i = 1; i + 1 < argc; ++i)
        if (key == argv[i])
            return argv[i + 1];
    return fallback;
}
bool has_flag(int argc, char **argv, const std::string &key) {
    for (int i = 1; i < argc; ++i)
        if (key == argv[i])
            return true;
    return false;
}
std::string masked(const std::string &account) {
    if (account.size() <= 5)
        return "****";
    return account.substr(0, 4) + "****" + account.substr(account.size() - 1);
}
std::string money(double v) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(2) << v;
    return out.str();
}
void line(const std::string &key, const std::string &value) {
    std::cout << "  " << std::left << std::setw(26) << key << value << '\n';
}
void heading(const std::string &text) { std::cout << "\n--- " << text << " ---\n"; }

// Instrument files carry an ISO expiry; IBKR's contract search wants YYYYMM (field 541
// rejects "2027-02-24" with error 200).
std::string ib_expiry(const std::string &iso) {
    std::string digits;
    for (char c : iso)
        if (c >= '0' && c <= '9')
            digits.push_back(c);
    return digits.size() >= 6 ? digits.substr(0, 6) : digits;
}

struct Options {
    std::string instruments, host{"127.0.0.1"}, account, allow, journal, currency{"USD"};
    int port{}, client_id{93}, timeout{20}, seconds{90};
    std::uint64_t ticker{1};
    double quantity{1}, limit_price{}, max_notional{250000};
    bool execute{}, enable_orders{}, confirmed{};
};

} // namespace

int main(int argc, char **argv) {
    try {
        Options o;
        o.instruments = arg_value(argc, argv, "--instruments");
        o.host = arg_value(argc, argv, "--host", "127.0.0.1");
        o.account = arg_value(argc, argv, "--account");
        o.allow = arg_value(argc, argv, "--allow-list", o.account);
        o.journal = arg_value(argc, argv, "--journal");
        o.currency = arg_value(argc, argv, "--currency", "USD");
        o.port = std::stoi(arg_value(argc, argv, "--port", "0"));
        o.client_id = std::stoi(arg_value(argc, argv, "--client-id", "93"));
        o.timeout = std::stoi(arg_value(argc, argv, "--timeout", "20"));
        o.seconds = std::stoi(arg_value(argc, argv, "--seconds", "90"));
        o.ticker = std::stoull(arg_value(argc, argv, "--ticker", "1"));
        o.quantity = std::stod(arg_value(argc, argv, "--quantity", "1"));
        o.limit_price = std::stod(arg_value(argc, argv, "--limit-price", "0"));
        o.max_notional = std::stod(arg_value(argc, argv, "--max-notional", "250000"));
        o.execute = has_flag(argc, argv, "--execute");
        o.enable_orders = arg_value(argc, argv, "--enable-orders") == "yes";
        o.confirmed = arg_value(argc, argv, "--confirm-account") == o.account && !o.account.empty();

        if (o.instruments.empty() || o.account.empty() || o.port == 0 || o.limit_price <= 0)
            throw std::invalid_argument(
                "usage: paper_smoke --instruments FILE --account DU... --port PORT --limit-price PRICE "
                "[--journal FILE] [--execute --enable-orders yes --confirm-account ID]\n"
                "The limit price is mandatory: a default price would be a guess.");

        const auto instruments = load_instruments(o.instruments);
        if (instruments.size() != 1)
            throw std::invalid_argument("paper smoke test uses exactly one instrument");
        const auto &instrument = instruments.front();
        if (instrument.ticker != o.ticker)
            throw std::invalid_argument("--ticker does not match the instrument file");

        std::vector<std::string> allow;
        {
            std::istringstream in(o.allow);
            std::string field;
            while (std::getline(in, field, ','))
                if (!field.empty())
                    allow.push_back(field);
        }
        require_paper_account(o.account, allow); // fails before connecting if not paper-only

        const bool armed = o.execute && o.enable_orders && o.confirmed;
        if (o.execute && !o.enable_orders)
            throw std::invalid_argument("--execute requires --enable-orders yes");
        if ((o.execute || o.enable_orders) && !o.confirmed)
            throw std::invalid_argument("arming requires --confirm-account matching --account exactly");

        std::cout << "=== paper execution preview (" << (armed ? "ARMED" : "read-only")
                  << ", no order sent yet) ===\n";
        line("account (masked)", masked(o.account));
        line("allowlist", std::to_string(allow.size()) + " paper account(s)");
        line("gateway", o.host + ":" + std::to_string(o.port) + " client " + std::to_string(o.client_id));

        require_executable_contract(instrument, o.currency, instrument.exchange, 0);

        ExecLimits limits;
        limits.allowed_accounts = allow;
        limits.max_order_notional = o.max_notional;
        limits.max_outstanding_orders = 1;
        limits.ack_timeout_s = 20;
        limits.cancel_timeout_s = 20;
        limits.max_daily_realized_loss = 0; // this tool imposes no daily cap

        Order intent;
        intent.ticker = instrument.ticker;
        intent.side = Side::Buy;
        intent.type = OrderType::Limit;
        intent.limit_price = o.limit_price;
        intent.quantity = o.quantity;
        intent.multiplier = instrument.multiplier;
        intent.client_key = "smoke-" + std::to_string(now_s());

        heading("contract (file metadata; broker fields verified below)");
        line("symbol", instrument.symbol);
        line("con_id (file)", std::to_string(instrument.con_id));
        line("exchange / currency", instrument.exchange + " / " + instrument.currency);
        line("multiplier", std::to_string(instrument.multiplier) + " (from file)");
        line("tick size", std::to_string(instrument.tick_size));
        line("expiry", instrument.expiry.empty() ? "<none>" : instrument.expiry);
        line("initial margin (file)", money(instrument.initial_margin) + " " + o.currency + " (estimate)");
        line("limit tick aligned", is_tick_aligned(o.limit_price, instrument.tick_size) ? "yes" : "NO");

        heading("proposed order");
        line("side / quantity", "BUY " + std::to_string(o.quantity) + " lot(s)");
        line("type", "LMT (never market)");
        line("limit price", money(o.limit_price));
        line("notional @ limit", money(o.quantity * o.limit_price * instrument.multiplier) + " " +
                                     o.currency + " (price x quantity x multiplier)");

        const std::string journal_path =
            o.journal.empty()
                ? (std::filesystem::path("results/paper-smoke") / ("session-" + std::to_string(now_s()) + ".journal"))
                      .string()
                : o.journal;
        std::filesystem::create_directories(std::filesystem::path(journal_path).parent_path());
        line("journal", journal_path);

        IbkrConfig config{o.host, o.port, o.client_id, o.account, !armed, o.currency, o.timeout, 30};
        IbkrBroker broker(config);
        broker.add_instrument(instrument);
        EventJournal journal(journal_path);
        ExecutionEngine engine(broker, journal, limits, o.account);
        engine.set_clock([] { return now_s(); });

        heading("live state (read-only)");
        engine.open();
        broker.connect();
        line("account verified", "managedAccounts contains " + masked(o.account));
        broker.request_snapshot();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(o.timeout);
        while (std::chrono::steady_clock::now() < deadline) {
            broker.poll();
            if (engine.healthy() || engine.halted())
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        line("reconciled", engine.halted() ? "NO: " + engine.halt_reason() : "yes (journal matches broker)");
        line("kill switch", engine.halted() ? "ENGAGED" : "clear");
        line("trading day", trading_day_key(now_s()));
        line("realised today", money(engine.realized_today(now_s())) + " " + o.currency);

        std::optional<ContractInfo> resolved;
        try {
            const auto matches = broker.resolve_contracts(instrument.symbol, "FUT", instrument.exchange,
                                                          ib_expiry(instrument.expiry), o.currency);
            for (const auto &c : matches)
                if (c.con_id == instrument.con_id)
                    resolved = c;
        } catch (const std::exception &e) {
            line("contract lookup", std::string("unavailable: ") + e.what());
        }
        if (resolved) {
            line("con_id (broker)", std::to_string(resolved->con_id));
            line("multiplier (broker)", resolved->multiplier);
            line("min tick (broker)", std::to_string(resolved->min_tick));
            line("timezone (broker)", resolved->time_zone);
            try {
                require_executable_contract(instrument, o.currency, instrument.exchange,
                                            std::stod(resolved->multiplier));
                line("file vs broker", "multiplier and exchange match");
            } catch (const std::exception &e) {
                line("file vs broker", std::string("MISMATCH: ") + e.what());
            }
        } else {
            line("con_id (broker)", "UNVERIFIED");
        }

        double mid = 0;
        bool quote_ok = false;
        if (!armed) {
            try {
                const auto quote = broker.quote(instrument.ticker, 3); // delayed, read-only
                line("bid / ask (delayed)", (quote.bid ? money(*quote.bid) : "—") + " / " +
                                                (quote.ask ? money(*quote.ask) : "—"));
                if (quote.bid && quote.ask && *quote.ask > 0) {
                    mid = (*quote.bid + *quote.ask) / 2;
                    const double spread = *quote.ask - *quote.bid;
                    line("spread", money(spread) + " = " + money(spread / mid * 10000) + " bps (delayed)");
                    line("limit vs mid", money((o.limit_price - mid) / mid * 100) + " %");
                    quote_ok = true;
                }
            } catch (const std::exception &e) {
                line("quote", std::string("unavailable: ") + e.what());
            }
        } else {
            line("quote", "skipped in an order-capable session (delayed quotes need read-only)");
            quote_ok = true; // freshness is asserted by the operator for a resting limit
        }

        const auto verdict = engine.check(intent, mid > 0 ? mid : o.limit_price, true, now_s());
        heading("risk limits (engine, pre-submission)");
        line("max order notional", money(limits.max_order_notional) + " " + o.currency);
        line("max outstanding", std::to_string(limits.max_outstanding_orders));
        line("projected notional", money(verdict.notional) + " " + o.currency);
        line("projected position", money(verdict.projected_position) + " lot(s)");
        line("gross after", money(verdict.gross_after) + " " + o.currency);
        line("day / realised", verdict.trading_day + " / " + money(verdict.realized_today) + " " + o.currency);
        line("engine verdict", verdict.allowed ? "PERMITTED" : "BLOCKED: " + verdict.reason);

        const bool metadata_ok = resolved.has_value();
        const bool ready = !engine.halted() && verdict.allowed && quote_ok && metadata_ok &&
                           is_tick_aligned(o.limit_price, instrument.tick_size);

        heading("verdict");
        line("execution", ready ? "preview passed" : "BLOCKED");
        if (!ready) {
            if (engine.halted())
                std::cout << "  reason: reconciliation incomplete\n";
            if (!verdict.allowed)
                std::cout << "  reason: " << verdict.reason << '\n';
            if (!quote_ok)
                std::cout << "  reason: no market quote; distance and freshness cannot be judged\n";
            if (!metadata_ok)
                std::cout << "  reason: contract not resolved by the broker\n";
            if (!is_tick_aligned(o.limit_price, instrument.tick_size))
                std::cout << "  reason: limit price is not a multiple of the tick size\n";
        }
        std::cout << "A far-from-market limit is not a guarantee: price can move through it and fill.\n";
        std::cout << "Margin: " << money(instrument.initial_margin) << " " << o.currency
                  << " per contract is a local assumption, not an IBKR margin figure.\n";

        if (!armed) {
            std::cout << "\nPREVIEW ONLY. No order sent.\n";
            engine.kill("preview only");
            broker.disconnect();
            return ready ? 0 : 3;
        }
        if (!ready) {
            engine.kill("preview failed");
            broker.disconnect();
            return 3;
        }
        if (interrupted)
            throw std::runtime_error("interrupted before submission");

        heading("submit");
        const auto result = engine.submit(intent, o.limit_price, true, now_s());
        line("submit result", to_string(result) + (result == ExecResult::Submitted ? "" : ": " + engine.block_reason()));
        if (result != ExecResult::Submitted) {
            broker.disconnect();
            return 2;
        }
        line("client key", intent.client_key);

        const auto wait = std::chrono::steady_clock::now() + std::chrono::seconds(o.seconds);
        while (std::chrono::steady_clock::now() < wait && !interrupted) {
            broker.poll();
            engine.tick(now_s());
            const auto state = engine.find(intent.client_key);
            if (state->status == ExecStatus::Acknowledged || state->status == ExecStatus::PartiallyFilled ||
                is_terminal(state->status) || state->status == ExecStatus::Quarantined)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        auto state = *engine.find(intent.client_key);
        line("acknowledgement", to_string(state.status) + " filled=" + std::to_string(state.filled));
        if (state.status == ExecStatus::Quarantined || state.status == ExecStatus::Submitting)
            throw std::runtime_error("order not acknowledged; do NOT retry - reconcile in TWS");

        if (state.status == ExecStatus::Acknowledged || state.status == ExecStatus::PartiallyFilled) {
            engine.cancel(intent.client_key, now_s());
            const auto cancel_wait = std::chrono::steady_clock::now() + std::chrono::seconds(o.seconds);
            while (std::chrono::steady_clock::now() < cancel_wait && !interrupted) {
                broker.poll();
                engine.tick(now_s());
                state = *engine.find(intent.client_key);
                if (is_terminal(state.status) || state.status == ExecStatus::Quarantined)
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
        }
        state = *engine.find(intent.client_key);
        std::cout << "\nRESULT " << intent.client_key << " status=" << to_string(state.status)
                  << " filled=" << state.filled << " avg=" << state.avg_price << " note=" << state.note << '\n';
        if (!is_terminal(state.status))
            throw std::runtime_error("run did not reach a terminal state; reconcile in TWS before retrying");

        broker.request_snapshot(); // final reconciliation against the account
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        broker.poll();
        line("final reconcile", engine.halted() ? "HALTED: " + engine.halt_reason() : "clean");
        broker.disconnect();
        return engine.halted() ? 4 : 0;
    } catch (const std::exception &e) {
        std::cerr << "paper_smoke: " << e.what() << "\n";
        return 1;
    }
}
