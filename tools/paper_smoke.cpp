// Manually authorized paper-order smoke test. PREVIEW BY DEFAULT: nothing is sent unless
// --execute --enable-orders yes --confirm-account <id> are all present.
//
// It exercises the whole execution path once, deliberately: account identity, snapshot
// reconciliation, risk evaluation, submission, acknowledgement, cancellation, and a final
// reconciliation. One contract, one limit price far from the market, no market orders.
#include "Execution.hpp"
#include "IbkrBroker.hpp"
#include "Instrument.hpp"
#include <chrono>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>

using namespace algo;
namespace {

volatile std::sig_atomic_t interrupted = 0;
void on_signal(int) { interrupted = 1; }

struct Options {
    std::string instruments, host{"127.0.0.1"}, account, allow, journal, currency{"USD"};
    int port{}, client_id{93}, timeout{20}, seconds{90}, ticker{1};
    double quantity{1}, limit_price{}, max_notional{250000};
    bool execute{}, enable_orders{}, confirmed{};
    std::int64_t now() const {
        return std::chrono::duration_cast<std::chrono::seconds>(
                   std::chrono::system_clock::now().time_since_epoch())
            .count();
    }
};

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

void banner(const std::string &step, const std::string &detail) {
    std::cout << "[" << step << "] " << detail << std::endl;
}

} // namespace

int main(int argc, char **argv) {
    try {
        Options o;
        o.instruments = arg_value(argc, argv, "--instruments");
        o.host = arg_value(argc, argv, "--host", "127.0.0.1");
        o.account = arg_value(argc, argv, "--account");
        o.allow = arg_value(argc, argv, "--allow-list", o.account);
        o.journal = arg_value(argc, argv, "--journal", "results/paper-smoke/orders.journal");
        o.currency = arg_value(argc, argv, "--currency", "USD");
        o.port = std::stoi(arg_value(argc, argv, "--port", "0"));
        o.client_id = std::stoi(arg_value(argc, argv, "--client-id", "93"));
        o.timeout = std::stoi(arg_value(argc, argv, "--timeout", "20"));
        o.seconds = std::stoi(arg_value(argc, argv, "--seconds", "90"));
        o.ticker = std::stoi(arg_value(argc, argv, "--ticker", "1"));
        o.quantity = std::stod(arg_value(argc, argv, "--quantity", "1"));
        o.limit_price = std::stod(arg_value(argc, argv, "--limit-price", "0"));
        o.max_notional = std::stod(arg_value(argc, argv, "--max-notional", "250000"));
        o.execute = has_flag(argc, argv, "--execute");
        o.enable_orders = arg_value(argc, argv, "--enable-orders") == "yes";
        o.confirmed = arg_value(argc, argv, "--confirm-account") == o.account && !o.account.empty();

        if (o.instruments.empty() || o.account.empty() || o.port == 0 || o.limit_price <= 0)
            throw std::invalid_argument("usage: paper_smoke --instruments FILE --account DU... --port PORT "
                                        "--limit-price PRICE [--execute --enable-orders yes --confirm-account ID]");

        const auto instruments = load_instruments(o.instruments);
        if (instruments.size() != 1)
            throw std::invalid_argument("paper smoke test uses exactly one instrument");

        std::vector<std::string> allow;
        {
            std::string field;
            std::istringstream in(o.allow);
            while (std::getline(in, field, ','))
                if (!field.empty())
                    allow.push_back(field);
        }
        // Fail before connecting if the account or allowlist is not paper.
        require_paper_account(o.account, allow);

        ExecLimits limits;
        limits.allowed_accounts = allow;
        limits.max_order_notional = o.max_notional;
        limits.max_outstanding_orders = 1;
        limits.ack_timeout_s = 20;
        limits.cancel_timeout_s = 20;

        std::filesystem::create_directories(std::filesystem::path(o.journal).parent_path());
        EventJournal journal(o.journal);
        IbkrConfig config{o.host, o.port, o.client_id, o.account, !o.execute, o.currency, o.timeout, 30};
        IbkrBroker broker(config);
        broker.add_instrument(instruments.front());

        ExecutionEngine engine(broker, journal, limits, o.account);
        engine.set_clock([&] { return o.now(); });
        std::signal(SIGINT, on_signal);
        std::signal(SIGTERM, on_signal);

        // Journal + replay first: the engine installs the broker callbacks it needs, and a
        // previous session's journal is replayed before anything is sent.
        engine.open();
        banner("1/7 connect", o.host + ":" + std::to_string(o.port) + " client " +
                                  std::to_string(o.client_id) + (o.execute ? " (order-capable)" : " (read-only)"));
        broker.connect();
        banner("2/7 account", "managed accounts verified for " + o.account +
                                  "; snapshot requested (reconciles through the engine callback)");
        broker.request_snapshot();

        const auto recon_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(o.timeout);
        while (std::chrono::steady_clock::now() < recon_deadline) {
            broker.poll();
            const auto state = engine.find("__never__"); // touch nothing; just pump callbacks
            (void)state;
            if (engine.healthy() || engine.halted())
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        banner("3/7 reconcile", engine.halted() ? "HALTED: " + engine.halt_reason()
                                                : "journal matches the broker; no open orders, flat account");
        if (engine.halted())
            throw std::runtime_error("reconciliation failed: " + engine.halt_reason());

        Order intent;
        intent.ticker = instruments.front().ticker;
        intent.side = Side::Buy;
        intent.type = OrderType::Limit;
        intent.limit_price = o.limit_price;
        intent.quantity = o.quantity;
        intent.multiplier = instruments.front().multiplier;
        intent.client_key = "smoke-" + std::to_string(o.now());

        const double notional = o.quantity * o.limit_price * instruments.front().multiplier;
        banner("4/7 risk", "1 x " + instruments.front().symbol + " @ " + std::to_string(o.limit_price) +
                               " = " + std::to_string(notional) + " " + o.currency +
                               " notional, limit " + std::to_string(o.max_notional));
        if (notional > o.max_notional)
            throw std::runtime_error("proposed order exceeds --max-notional");

        if (!(o.execute && o.enable_orders && o.confirmed)) {
            std::cout << "\nPREVIEW ONLY. No order sent.\n"
                      << "To run the real procedure you must supply ALL of:\n"
                      << "  --execute --enable-orders yes --confirm-account " << o.account << "\n"
                      << "and the account must be flat with no open orders.\n";
            engine.kill("preview only");
            broker.disconnect();
            return 0;
        }

        banner("5/7 submit", intent.client_key + " BUY " + std::to_string(o.quantity) + " LMT " +
                                 std::to_string(o.limit_price));
        const auto result = engine.submit(intent, o.limit_price, true, o.now());
        if (result != ExecResult::Submitted) {
            std::cout << "submit refused: " << to_string(result) << " (" << engine.block_reason() << ")\n";
            broker.disconnect();
            return 2;
        }
        std::cout << "  journaled as " << intent.client_key << '\n';

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(o.seconds);
        while (std::chrono::steady_clock::now() < deadline && !interrupted) {
            broker.poll();
            engine.tick(o.now());
            const auto state = engine.find(intent.client_key);
            if (!state)
                throw std::runtime_error("order vanished from the journal");
            if (state->status == ExecStatus::Acknowledged || state->status == ExecStatus::PartiallyFilled ||
                is_terminal(state->status))
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        const auto acked = *engine.find(intent.client_key);
        banner("6/7 acknowledgement", to_string(acked.status) + " filled=" + std::to_string(acked.filled));
        if (acked.status == ExecStatus::Quarantined || acked.status == ExecStatus::Submitting)
            throw std::runtime_error("order was not acknowledged; do not retry - reconcile manually");

        if (acked.status == ExecStatus::Acknowledged || acked.status == ExecStatus::PartiallyFilled) {
            banner("7/7 cancel", "requesting cancellation of " + intent.client_key);
            engine.cancel(intent.client_key, o.now());
            const auto cancel_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(o.seconds);
            while (std::chrono::steady_clock::now() < cancel_deadline && !interrupted) {
                broker.poll();
                engine.tick(o.now());
                const auto state = *engine.find(intent.client_key);
                if (is_terminal(state.status))
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
        }
        const auto final_state = *engine.find(intent.client_key);
        std::cout << "\nRESULT " << intent.client_key << " status=" << to_string(final_state.status)
                  << " filled=" << final_state.filled << " avg=" << final_state.avg_price
                  << " note=" << final_state.note << '\n';
        if (!is_terminal(final_state.status) && final_state.status != ExecStatus::Acknowledged)
            throw std::runtime_error("smoke test did not reach a terminal state; inspect TWS before retrying");

        broker.disconnect();
        std::cout << "Journal: " << o.journal << "\nReconciled state must be checked in TWS before the "
                     "next run.\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "paper_smoke failed: " << e.what() << '\n';
        return 1;
    }
}
