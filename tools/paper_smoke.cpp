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
#include "ExternalBaseline.hpp"
#include "Instrument.hpp"
#include "PriceSource.hpp"
#include "SmokeConfig.hpp"
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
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
    std::string symbol, baseline_path, side{"buy"};
    int port{}, client_id{93}, timeout{20}, seconds{90};
    std::uint64_t ticker{1};
    double quantity{1}, limit_price{}, max_notional{250000};
    double max_gross{}, max_account_gross{}, max_position{}, min_cash_buffer{}, max_daily_loss{};
    bool execute{}, enable_orders{}, confirmed{};
};

std::string sec_type(AssetClass a) {
    switch (a) {
    case AssetClass::Stock: return "STK";
    case AssetClass::Future: return "FUT";
    case AssetClass::Crypto: return "CRYPTO";
    case AssetClass::Option: return "OPT";
    }
    return "STK";
}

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
        o.max_gross = std::stod(arg_value(argc, argv, "--max-gross", "0"));
        o.max_account_gross = std::stod(arg_value(argc, argv, "--max-account-gross", "0"));
        o.max_position = std::stod(arg_value(argc, argv, "--max-position", "0"));
        o.min_cash_buffer = std::stod(arg_value(argc, argv, "--min-cash-buffer", "0"));
        o.max_daily_loss = std::stod(arg_value(argc, argv, "--max-daily-loss", "0"));
        o.symbol = arg_value(argc, argv, "--symbol");
        o.baseline_path = arg_value(argc, argv, "--baseline");
        o.side = arg_value(argc, argv, "--side", "buy");
        o.execute = has_flag(argc, argv, "--execute");
        o.enable_orders = arg_value(argc, argv, "--enable-orders") == "yes";
        o.confirmed = arg_value(argc, argv, "--confirm-account") == o.account && !o.account.empty();

        if (o.instruments.empty() || o.account.empty() || o.port == 0 || o.limit_price <= 0)
            throw std::invalid_argument(
                "usage: paper_smoke --instruments FILE --account DU... --port PORT --limit-price PRICE "
                "[--journal FILE] [--execute --enable-orders yes --confirm-account ID]\n"
                "The limit price is mandatory: a default price would be a guess.");

        std::vector<Instrument> instruments;
        {
            std::istringstream files(o.instruments);
            std::string file;
            while (std::getline(files, file, ',')) {
                if (file.empty())
                    continue;
                for (const auto &i : load_instruments(file))
                    instruments.push_back(i);
            }
        }
        if (instruments.empty())
            throw std::invalid_argument("no instruments loaded from --instruments");
        const Instrument *chosen = nullptr;
        if (!o.symbol.empty()) {
            for (const auto &i : instruments)
                if (i.symbol == o.symbol)
                    chosen = &i;
            if (!chosen)
                throw std::invalid_argument("--symbol " + o.symbol + " is not in the instrument files");
        } else if (instruments.size() == 1) {
            chosen = &instruments.front();
        } else {
            throw std::invalid_argument("several instruments loaded; pass --symbol to pick the one to trade");
        }
        const Instrument &instrument = *chosen;
        if (!o.symbol.empty() && instrument.ticker != o.ticker)
            o.ticker = instrument.ticker; // the file is authoritative, and only one file per symbol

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
        limits.max_gross_notional = o.max_gross;
        limits.max_account_gross_notional = o.max_account_gross;
        limits.max_position_contracts = o.max_position;
        limits.require_cash_coverage = instrument.asset_class == AssetClass::Stock;
        limits.min_cash_buffer = o.min_cash_buffer;
        limits.ack_timeout_s = 20;
        limits.cancel_timeout_s = 20;
        limits.max_daily_realized_loss = o.max_daily_loss; // 0 disables; realised-only by design

        Order intent;
        intent.ticker = instrument.ticker;
        intent.side = o.side == "sell" ? Side::Sell : Side::Buy;
        intent.type = OrderType::Limit;
        intent.limit_price = o.limit_price;
        intent.quantity = o.quantity;
        intent.multiplier = instrument.multiplier;
        intent.client_key = "smoke-" + std::to_string(now_s());

        // Approved external inventory, if any. Absent means the account must reconcile flat.
        std::optional<ExternalBaseline> baseline;
        const std::string baseline_path =
            o.baseline_path.empty() ? default_baseline_path(o.account) : o.baseline_path;
        if (std::filesystem::exists(baseline_path)) {
            baseline = load_baseline(baseline_path, o.account, now_s(), limits.max_external_baseline_age_s);
            line("external baseline", "loaded (" + std::to_string(baseline->holdings.size()) +
                                          " approved holding(s), age " +
                                          std::to_string((now_s() - baseline->updated_s) / 3600) + "h)");
        } else {
            line("external baseline", "none: the account must reconcile flat");
        }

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
        line("side / quantity", (o.side == "sell" ? "SELL " : "BUY ") + std::to_string(o.quantity) +
                                     (instrument.asset_class == AssetClass::Stock ? " share(s)" : " lot(s)"));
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

        // Armed clears read_only, so the quote must be requested explicitly or the price
        // gate below can never pass. See include/SmokeConfig.hpp.
        IbkrConfig config = paper_smoke_config(o.host, o.port, o.client_id, o.account, armed,
                                               o.currency, o.timeout);
        IbkrBroker broker(config);
        for (const auto &i : instruments)
            broker.add_instrument(i);
        EventJournal journal(journal_path);
        ExecutionEngine engine(broker, journal, limits, o.account);
        engine.set_clock([] { return now_s(); });
        if (baseline)
            engine.set_external_baseline(*baseline);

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
            // Resolve broadly and match the instrument's con_id: a futures expiry in the
            // file is the last trade date, which need not be the delivery month IBKR labels.
            const auto matches = broker.resolve_contracts(instrument.symbol, sec_type(instrument.asset_class),
                                                          instrument.exchange, "", o.currency);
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
        PriceMark order_mark{}; // Missing until a quote arrives
        {
            try {
                const auto quote = broker.quote(instrument.ticker, 3); // delayed, read-only
                line("bid / ask (delayed)", (quote.bid ? money(*quote.bid) : "—") + " / " +
                                                (quote.ask ? money(*quote.ask) : "—"));
                if (quote.bid && quote.ask && *quote.ask > 0) {
                    mid = (*quote.bid + *quote.ask) / 2;
                    const double spread = *quote.ask - *quote.bid;
                    line("spread", money(spread) + " = " + money(spread / mid * 10000) + " bps (delayed)");
                    line("limit vs mid", money((o.limit_price - mid) / mid * 100) + " %");
                    order_mark = PriceMark{mid, quote.market_data_type == 1 ? PriceSource::Live
                                                                          : PriceSource::Delayed,
                                           now_s()};
                    quote_ok = true;
                }
            } catch (const std::exception &e) {
                line("quote", std::string("unavailable: ") + e.what());
            }
        }
        if (order_mark.source != PriceSource::Missing) {
            line("price source", to_string(order_mark.source) + ", age " +
                                     std::to_string(now_s() - order_mark.as_of_s) + "s, uncertainty " +
                                     money(price_uncertainty(order_mark, limits.price_policy) * 10000) + " bps");
        }

        const auto verdict = engine.check(intent, order_mark, now_s());
        heading("risk limits (engine, pre-submission)");
        line("max order notional", money(limits.max_order_notional) + " " + o.currency);
        line("max outstanding", std::to_string(limits.max_outstanding_orders));
        line("projected notional", money(verdict.notional) + " " + o.currency);
        line("projected position", money(verdict.projected_position) + " lot(s)");
        line("gross after", money(verdict.gross_after) + " " + o.currency);
        line("day / realised", verdict.trading_day + " / " + money(verdict.realized_today) + " " + o.currency);
        line("daily loss cap", limits.max_daily_realized_loss > 0
                                   ? money(limits.max_daily_realized_loss) + " " + o.currency +
                                         " realised (not a bound on an open position)"
                                   : "disabled");
        line("strategy gross after", money(verdict.gross_after) + " " + o.currency +
                                         (limits.max_gross_notional > 0 ? " (cap " + money(limits.max_gross_notional) + ")"
                                                                        : ""));
        line("external exposure", money(verdict.external_notional) + " " + o.currency +
                                      (verdict.baseline_loaded ? " (approved baseline: " + verdict.external_marks + ")"
                                                               : " (no baseline)"));
        line("external bound", money(verdict.external_notional_bound) + " " + o.currency +
                                   " (widened by mark uncertainty)");
        line("account gross after", money(verdict.account_gross_after) + " " + o.currency +
                                        (limits.max_account_gross_notional > 0
                                             ? " (cap " + money(limits.max_account_gross_notional) + ")"
                                             : " (no account cap set)"));
        line("cash", verdict.cash_known ? money(verdict.cash) + " " + o.currency : "UNVERIFIED");
        if (instrument.asset_class == AssetClass::Stock)
            line("cash after", verdict.cash_known ? money(verdict.cash - verdict.notional) + " " + o.currency
                                                  : "UNVERIFIED");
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
                std::cout << "  reason: no current market price; a close or operator mark cannot price "
                             "an order\n";
            if (!metadata_ok)
                std::cout << "  reason: contract not resolved by the broker\n";
            if (!is_tick_aligned(o.limit_price, instrument.tick_size))
                std::cout << "  reason: limit price is not a multiple of the tick size\n";
        }
        std::cout << "A far-from-market limit is not a guarantee: price can move through it and fill.\n";
        if (verdict.external_notional > 0)
            std::cout << "Approved external holdings are measured, never traded: this run cannot close, "
                         "reduce or offset them.\n";
        std::cout << "Margin: " << money(instrument.initial_margin) << " " << o.currency
                  << " per contract is a local assumption, not an IBKR margin figure.\n";

        if (armed && ready)
            std::cout << "\nIf this fills (partly or fully) the position is identified by client key "
                         << intent.client_key
                         << " and by the journal record that produced it; it is monitored only by "
                            "reconciliation. Closing it needs a separate authorization - this tool has "
                            "no flatten path.\n";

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
        bool alerted = false;
        // Every uncertain outcome leaves a file next to the journal, whatever path got us
        // there: a thrown exception must not be the only trace of a live order.
        auto write_alert = [&](const std::string &status, double filled) {
            const auto alert = append_alert(journal_path, now_s(), masked(o.account), intent.client_key,
                                            status, filled, engine.halt_reason());
            alerted = true;
            std::cout << "\n*** ATTENTION: order " << intent.client_key << " is " << status
                      << " (filled " << filled << "); nothing was resent. Reconcile in TWS before "
                         "any further run. ***\n"
                      << "*** alert written to " << alert << " ***\n";
        };
        try {
        const auto result = engine.submit(intent, order_mark, now_s());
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
        if (state.status == ExecStatus::Quarantined || state.status == ExecStatus::Submitting) {
            write_alert(to_string(state.status), state.filled);
            throw std::runtime_error("order not acknowledged; do NOT retry - reconcile in TWS");
        }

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
        // An uncertain outcome is loud, not a quiet non-zero exit: it is written next to the
        // journal so it outlives the terminal window.
        if (!is_terminal(state.status) || engine.halted())
            write_alert(to_string(state.status), state.filled);
        if (!is_terminal(state.status))
            throw std::runtime_error("run did not reach a terminal state; reconcile in TWS before retrying");

        broker.request_snapshot(); // final reconciliation against the account
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        broker.poll();
        line("final reconcile", engine.halted() ? "HALTED: " + engine.halt_reason() : "clean");
        broker.disconnect();
        return engine.halted() ? 4 : 0;
        } catch (const std::exception &e) {
            // Any failure after the order left this process is an uncertain outcome: leave the
            // evidence behind and exit with a distinct code instead of a bare exception.
            const auto found = engine.find(intent.client_key);
            if (!alerted && found)
                write_alert(to_string(found->status), found->filled);
            else if (!alerted)
                write_alert("unknown", 0);
            std::cerr << "paper_smoke: " << e.what() << "\n";
            return 5;
        }
    } catch (const std::exception &e) {
        std::cerr << "paper_smoke: " << e.what() << "\n";
        return 1;
    }
}
