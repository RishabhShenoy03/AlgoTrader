// Unexpected-fill recovery report. READ-ONLY.
//
// Answers, from durable evidence rather than from what a process happened to remember:
// what the journal booked, what the broker holds, which orders are still working, what the
// exposure is, and what an operator should do next. It never submits, cancels or flattens
// anything, and it exits non-zero when the evidence does not add up.
//
// The manual close path is deliberately a *separate* authorized run of paper_smoke with
// --side sell; this tool only prints the command skeleton.
#include "Broker.hpp"
#include "Execution.hpp"
#include "ExternalBaseline.hpp"
#include "IbkrBroker.hpp"
#include "Instrument.hpp"
#include "PriceSource.hpp"
#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>

using namespace algo;
namespace {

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
std::string money(double v) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(2) << v;
    return out.str();
}
void line(const std::string &key, const std::string &value) {
    std::cout << "  " << std::left << std::setw(26) << key << value << '\n';
}
void heading(const std::string &text) { std::cout << "\n--- " << text << " ---\n"; }
std::string signed_qty(double q) { return (q > 0 ? "+" : "") + money(q); }

} // namespace

int main(int argc, char **argv) {
    try {
        const std::string account = arg_value(argc, argv, "--account");
        const std::string instruments_arg = arg_value(argc, argv, "--instruments");
        const std::string journal_path = arg_value(argc, argv, "--journal");
        const std::string baseline_arg = arg_value(argc, argv, "--baseline");
        const std::string currency = arg_value(argc, argv, "--currency", "USD");
        const int port = std::stoi(arg_value(argc, argv, "--port", "0"));
        const int client_id = std::stoi(arg_value(argc, argv, "--client-id", "97"));
        const int timeout = std::stoi(arg_value(argc, argv, "--timeout", "20"));

        if (account.empty() || instruments_arg.empty() || journal_path.empty() || port == 0)
            throw std::invalid_argument(
                "usage: paper_recover --account DU... --instruments a.csv[,b.csv] --journal FILE "
                "--port 4002 [--baseline FILE]\n"
                "Read-only. It reports state and an action plan; it never trades.");

        std::vector<Instrument> catalogue;
        {
            std::istringstream files(instruments_arg);
            std::string file;
            while (std::getline(files, file, ',')) {
                if (file.empty())
                    continue;
                for (const auto &i : load_instruments(file))
                    catalogue.push_back(i);
            }
        }

        std::cout << "=== recovery report (read-only) ===\n";
        line("account", masked_account(account));
        line("journal", journal_path);
        line("journal exists", std::filesystem::exists(journal_path) ? "yes" : "no");

        IbkrConfig config{"127.0.0.1", port, client_id, account, true /* read_only */, currency, timeout, 30};
        config.allow_quotes = true;
        IbkrBroker broker(config);
        for (const auto &i : catalogue)
            broker.add_instrument(i);

        ExecLimits limits;
        limits.allowed_accounts = {account};
        EventJournal journal(journal_path);
        ExecutionEngine engine(broker, journal, limits, account);
        engine.set_clock([] { return now_s(); });
        if (!baseline_arg.empty() && std::filesystem::exists(baseline_arg))
            engine.set_external_baseline(load_baseline(baseline_arg, account, now_s(), 0));
        engine.open(); // replay only: no submission path is reachable from here

        // One connection for the snapshot, and the engine's replayed journal for the
        // records. reconcile() is NOT called: this tool must not append to the journal it is
        // reporting on, so the broker and journal sides are compared here instead.
        BrokerSnapshot snapshot;
        bool have_snapshot = false;
        try {
            IbkrConfig read_config = config;
            read_config.client_id += 1;
            IbkrBroker reader(read_config);
            for (const auto &i : catalogue)
                reader.add_instrument(i);
            reader.set_callbacks({.on_snapshot = [&](const BrokerSnapshot &s) {
                                      if (s.complete) {
                                          snapshot = s;
                                          have_snapshot = true;
                                      }
                                  },
                                  .on_error = [](const std::string &e) {
                                      std::cerr << "IBKR error: " << e << "\n";
                                  }});
            reader.connect();
            reader.request_snapshot();
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout);
            while (std::chrono::steady_clock::now() < deadline && !have_snapshot) {
                reader.poll();
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            reader.disconnect();
        } catch (const std::exception &e) {
            line("broker", std::string("unreachable: ") + e.what());
        }
        (void)broker; // the engine's adapter is only a callback sink; it never connects here

        heading("journal (durable evidence)");
        line("orders recorded", std::to_string(engine.orders().size()));
        line("realised P&L", money(engine.realized_pnl()) + " " + currency);
        line("reconciliation", engine.halted() ? "HALTED: " + engine.halt_reason() : "clean");

        bool unresolved = false;
        for (const auto &o : engine.orders()) {
            const bool working = !is_terminal(o.status) || o.status == ExecStatus::Quarantined;
            unresolved = unresolved || o.status == ExecStatus::Quarantined;
            std::cout << "  " << std::left << std::setw(18) << o.client_key << to_string(o.status)
                      << "  ticker " << o.order.ticker << "  " << (o.order.side == Side::Buy ? "buy " : "sell ")
                      << money(o.order.quantity) << " @ "
                      << (o.order.limit_price ? money(*o.order.limit_price) : "mkt") << "  filled "
                      << money(o.filled) << "  avg " << money(o.avg_price);
            if (!o.note.empty())
                std::cout << "  [" << o.note << "]";
            std::cout << (working ? "  <-- needs attention" : "") << '\n';
        }

        heading("positions (journal vs broker)");
        std::map<std::uint64_t, double> broker_qty;
        if (have_snapshot)
            for (const auto &[ticker, qty] : snapshot.positions)
                broker_qty[ticker] = qty;
        bool mismatch = false;
        std::map<std::uint64_t, bool> seen;
        for (const auto &i : catalogue)
            seen[i.ticker] = true;
        for (const auto &[ticker, qty] : broker_qty)
            seen[ticker] = true;
        for (const auto &[ticker, _] : seen) {
            const double managed = engine.position(ticker);
            const double external = engine.external_position(ticker);
            const auto it = broker_qty.find(ticker);
            const double broker_q = it == broker_qty.end() ? 0.0 : it->second;
            if (std::abs(managed) < 1e-9 && std::abs(external) < 1e-9 && std::abs(broker_q) < 1e-9)
                continue;
            const bool ok = have_snapshot && std::abs(broker_q - (managed + external)) < 1e-9;
            mismatch = mismatch || (have_snapshot && !ok);
            std::cout << "  ticker " << std::setw(4) << ticker << "  managed " << std::setw(12)
                      << signed_qty(managed) << "  external " << std::setw(12) << signed_qty(external)
                      << "  broker " << std::setw(12) << signed_qty(broker_q)
                      << (have_snapshot ? (ok ? "  ok" : "  MISMATCH") : "  (no snapshot)") << '\n';
        }

        heading("working orders at the broker");
        if (!have_snapshot) {
            std::cout << "  unknown: no complete snapshot\n";
        } else if (snapshot.open_orders.empty()) {
            std::cout << "  none\n";
        } else {
            for (const auto &s : snapshot.open_orders)
                std::cout << "  " << s.order.client_key << "  id " << s.order.id << "  "
                          << (s.order.side == Side::Buy ? "buy " : "sell ") << money(s.order.quantity)
                          << " @ " << (s.order.limit_price ? money(*s.order.limit_price) : "mkt")
                          << "  filled " << money(s.filled_quantity) << '\n';
        }

        heading("exposure");
        double total = 0;
        bool priced = true;
        for (const auto &i : catalogue) {
            const double managed = engine.position(i.ticker);
            const double external = engine.external_position(i.ticker);
            const auto bq = broker_qty.find(i.ticker);
            const double broker_only = bq == broker_qty.end() ? 0.0 : bq->second - (managed + external);
            if (std::abs(managed) < 1e-9 && std::abs(external) < 1e-9 && std::abs(broker_only) < 1e-9)
                continue;
            double mark = 0;
            PriceSource source = PriceSource::Missing;
            if (const auto *h = engine.external_baseline() ? engine.external_baseline()->by_ticker(i.ticker)
                                                           : nullptr) {
                mark = h->mark_price;
                source = price_source_from_string(h->mark_source);
            }
            if (source == PriceSource::Missing) {
                mark = 0; // no mark in the baseline: exposure is reported as unbounded
            }
            if (mark <= 0) {
                std::cout << "  " << i.symbol << ": no usable price -> exposure cannot be bounded\n";
                priced = false;
                continue;
            }
            // Exposure is measured on the broker's net quantity: it includes anything the
            // journal cannot account for, which is exactly what an operator needs to see.
            const auto it = broker_qty.find(i.ticker);
            const double net = it == broker_qty.end() ? managed + external : it->second;
            const double exposure = std::abs(net) * mark * i.multiplier;
            total += exposure;
            std::cout << "  " << std::left << std::setw(6) << i.symbol << money(net) << " x " << money(mark)
                      << " (" << to_string(source) << ") x " << i.multiplier << " = " << money(exposure)
                      << " " << currency;
            if (std::abs(net - (managed + external)) > 1e-9)
                std::cout << "   <-- includes " << money(net - (managed + external)) << " unexplained";
            std::cout << '\n';
        }
        line("total", priced ? money(total) + " " + currency : "INCOMPLETE: a position has no price");
        line("margin", "not reported by this tool; instrument initial_margin is a local assumption");

        heading("operator action plan");
        std::cout << "  1. Do not resubmit anything. A quarantined order may exist at the broker.\n"
                     "  2. Open TWS and confirm the order and position against this report.\n"
                     "  3. If an order is still working: cancel it in TWS (this tool will not).\n"
                     "  4. If a position exists that was not intended: decide deliberately whether to\n"
                     "     close it. Closing is a separate, explicitly authorized run - no automatic\n"
                     "     flatten, and never a market order:\n"
                     "       ./build/ibkr/paper_smoke --instruments <catalogue> --symbol <SYM> --side sell \\\n"
                     "         --quantity <qty> --limit-price <tick-aligned price> --execute \\\n"
                     "         --enable-orders yes --confirm-account <account> --journal <NEW journal>\n"
                     "  5. After the broker state matches the journal, start a fresh session journal.\n"
                     "  6. Keep this journal file: it is the evidence.\n";

        const bool clean = !engine.halted() && !unresolved && !mismatch && have_snapshot && priced;
        heading("verdict");
        line("state", clean ? "consistent: nothing needs attention"
                            : "ATTENTION REQUIRED: see the entries marked above");
        if (!have_snapshot)
            std::cout << "  no complete broker snapshot: the broker side of this report is unknown\n";
        if (engine.halted())
            std::cout << "  half/unreconciled journal: " << engine.halt_reason() << '\n';

        return clean ? 0 : 3;
    } catch (const std::exception &e) {
        std::cerr << "paper_recover: " << e.what() << "\n";
        return 1;
    }
}
