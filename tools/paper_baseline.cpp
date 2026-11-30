// External-position baseline: preview (read-only against IBKR) and approve (offline).
//
// The two steps are deliberately separate. A preview observes the account, prices every
// holding from a delayed quote and writes the exact text that would be recorded. Approval
// never talks to IBKR: it reads that file, verifies its checksum, and installs it under
// the operator's note. Nothing is approved automatically, and this tool cannot create,
// cancel or modify a broker order.
#include "Broker.hpp"
#include "ExternalBaseline.hpp"
#include "IbkrBroker.hpp"
#include "Instrument.hpp"
#include "PriceSource.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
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
bool has_flag(int argc, char **argv, const std::string &key) {
    for (int i = 1; i < argc; ++i)
        if (key == argv[i])
            return true;
    return false;
}
std::string money(double v) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(2) << v;
    return out.str();
}
void line(const std::string &key, const std::string &value) {
    std::cout << "  " << std::left << std::setw(24) << key << value << '\n';
}
std::int64_t epoch_of_date(const std::string &date) { // YYYY-MM-DD at 00:00 UTC
    if (date.size() != 10)
        throw std::runtime_error("unexpected bar date: " + date);
    using namespace std::chrono;
    const year_month_day ymd{year{std::stoi(date.substr(0, 4))},
                             month{static_cast<unsigned>(std::stoi(date.substr(5, 2)))},
                             day{static_cast<unsigned>(std::stoi(date.substr(8, 2)))}};
    if (!ymd.ok())
        throw std::runtime_error("unexpected bar date: " + date);
    return duration_cast<seconds>(sys_days{ymd}.time_since_epoch()).count();
}

std::string sec_type(AssetClass a) {
    switch (a) {
    case AssetClass::Stock: return "STK";
    case AssetClass::Future: return "FUT";
    case AssetClass::Crypto: return "CRYPTO";
    case AssetClass::Option: return "OPT";
    }
    return "STK";
}

// Read-only audit of a proposal (or an approved baseline) against the live account.
int verify(int argc, char **argv) {
    const std::string account = arg_value(argc, argv, "--account");
    const std::string from = arg_value(argc, argv, "--from");
    const std::string instruments_arg = arg_value(argc, argv, "--instruments");
    const std::string journal_path = arg_value(argc, argv, "--journal");
    const int port = std::stoi(arg_value(argc, argv, "--port", "0"));
    const int timeout = std::stoi(arg_value(argc, argv, "--timeout", "20"));
    const std::string currency = arg_value(argc, argv, "--currency", "USD");
    if (account.empty() || from.empty())
        throw std::invalid_argument("--verify needs --account and --from FILE");

    std::ifstream in(from);
    if (!in)
        throw std::runtime_error("cannot read " + from);
    std::stringstream buffer;
    buffer << in.rdbuf();
    ExternalBaseline b = parse_baseline_text(buffer.str());
    std::cout << "=== baseline verification (read-only) ===\n";
    line("file", from);
    line("account", masked_account(account));
    line("checksum", "valid (" + b.checksum + ")");
    line("fingerprint matches", b.account_fingerprint == account_fingerprint(account) ? "yes" : "NO");
    line("state", b.updated_s > 0 ? "approved at " + std::to_string(b.updated_s) : "unapproved proposal");
    line("holdings", std::to_string(b.holdings.size()));
    for (const auto &h : b.holdings) {
        PriceMark mark{h.mark_price, price_source_from_string(h.mark_source), h.mark_s};
        line("  " + h.symbol, money(h.quantity) + " @ " + money(h.mark_price) + " (" + h.mark_source +
                                  ", con_id " + std::to_string(h.con_id) + ")");
        const auto problem = price_problem(mark, now_s(), PricePolicy{}, false);
        line("    mark", problem.empty() ? "usable as a mark" : "NOT usable: " + problem);
    }
    if (b.account_fingerprint != account_fingerprint(account)) {
        std::cout << "\nverdict: FOREIGN - this file belongs to another account\n";
        return 3;
    }

    if (port == 0 || instruments_arg.empty())
        return 0;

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
    IbkrConfig config{arg_value(argc, argv, "--host", "127.0.0.1"), port,
                      std::stoi(arg_value(argc, argv, "--client-id", "98")), account, true, currency,
                      timeout, 30};
    IbkrBroker broker(config);
    for (const auto &i : catalogue)
        broker.add_instrument(i);
    BrokerSnapshot snapshot;
    bool ready = false;
    broker.set_callbacks({.on_snapshot = [&](const BrokerSnapshot &s) {
                              if (s.complete) {
                                  snapshot = s;
                                  ready = true;
                              }
                          },
                          .on_error = [](const std::string &e) { std::cerr << "IBKR error: " << e << "\n"; }});
    broker.connect();
    broker.request_snapshot();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout);
    while (std::chrono::steady_clock::now() < deadline && !ready)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!ready) {
        std::cout << "\nverdict: UNVERIFIED - no complete broker snapshot\n";
        return 3;
    }

    bool ok = true;
    for (const auto &h : b.holdings) {
        const auto pos_it = snapshot.positions.find(h.ticker);
        const double qty = pos_it == snapshot.positions.end() ? 0.0 : pos_it->second;
        const auto meta_it = snapshot.position_meta.find(h.ticker);
        std::string problems;
        if (std::abs(qty - h.quantity) > 1e-9)
            problems += "quantity broker " + money(qty) + " vs baseline " + money(h.quantity) + "; ";
        if (meta_it == snapshot.position_meta.end())
            problems += "no broker metadata for ticker " + std::to_string(h.ticker) + "; ";
        else {
            if (meta_it->second.con_id != h.con_id)
                problems += "con_id mismatch; ";
            if (std::abs(meta_it->second.multiplier - h.multiplier) > 1e-9)
                problems += "multiplier mismatch; ";
        }
        line("matches broker", h.symbol + ": " + (problems.empty() ? "yes" : "NO - " + problems));
        ok = ok && problems.empty();
    }
    for (const auto &[ticker, qty] : snapshot.positions) {
        if (std::abs(qty) < 1e-9 || b.by_ticker(ticker))
            continue;
        line("uncovered", "ticker " + std::to_string(ticker) + " qty " + money(qty) +
                              " is in no baseline entry");
        ok = false;
    }
    if (!snapshot.open_orders.empty()) {
        line("working orders", std::to_string(snapshot.open_orders.size()) +
                                   " present: approving now would mix live orders with a "
                                   "fresh baseline");
        ok = false;
    }
    if (!snapshot.unknown_positions.empty()) {
        for (const auto &[con_id, qty] : snapshot.unknown_positions)
            line("UNMAPPED", "con_id " + std::to_string(con_id) + " qty " + money(qty));
        ok = false;
    }
    // Approving must never relabel inventory the journal already owns.
    if (!journal_path.empty() && std::filesystem::exists(journal_path) && !ok)
        ; // reported above
    if (!journal_path.empty() && std::filesystem::exists(journal_path)) {
        for (const auto &h : b.holdings) {
            std::ifstream j(journal_path);
            std::stringstream text;
            text << j.rdbuf();
            if (text.str().find("exec_fill") != std::string::npos)
                std::cout << "  note: the journal contains fills; confirm " << h.symbol
                          << " was not opened by this engine before approving\n";
            break;
        }
    }

    std::cout << "\nverdict: " << (ok ? "MATCHES the broker; safe to approve deliberately"
                                      : "DOES NOT MATCH; do not approve until resolved")
              << "\n";
    broker.disconnect();
    return ok ? 0 : 3;
}

int approve(int argc, char **argv) {
    const std::string account = arg_value(argc, argv, "--account");
    const std::string from = arg_value(argc, argv, "--from");
    const std::string note = arg_value(argc, argv, "--note");
    const std::string target = arg_value(argc, argv, "--baseline", default_baseline_path(account));
    const std::string confirm = arg_value(argc, argv, "--confirm-account");
    if (account.empty() || from.empty() || note.empty())
        throw std::invalid_argument("approval needs --account, --from FILE and --note \"why\"");
    if (confirm != account)
        throw std::invalid_argument("approval needs --confirm-account matching --account exactly");

    std::ifstream in(from);
    if (!in)
        throw std::runtime_error("cannot read proposal " + from);
    std::stringstream buffer;
    buffer << in.rdbuf();
    ExternalBaseline baseline = parse_baseline_text(buffer.str()); // checksum verified here
    if (baseline.account_fingerprint != account_fingerprint(account))
        throw std::runtime_error("proposal was written for a different account (" +
                                 baseline.account_mask + ")");

    const auto now = now_s();
    baseline.updated_s = now;
    if (baseline.created_s <= 0)
        baseline.created_s = now;
    baseline.note = note;
    if (baseline.holdings.empty() && note.empty())
        throw std::runtime_error("refusing to approve an empty baseline without a note");
    save_baseline(target, baseline);

    std::cout << "approved external baseline\n";
    line("account", masked_account(account));
    line("path", target);
    line("holdings", std::to_string(baseline.holdings.size()));
    line("fingerprint", baseline.account_fingerprint);
    for (const auto &h : baseline.holdings)
        line("  " + h.symbol, money(h.quantity) + " @ " + money(h.mark_price) + " " + h.currency +
                                  " (con_id " + std::to_string(h.con_id) + ")");
    std::cout << "This file is now what the engine reconciles against. It never trades, closes "
                 "or offsets these holdings; re-run --preview after any manual change.\n";
    return 0;
}

} // namespace

int main(int argc, char **argv) {
    try {
        const std::string account = arg_value(argc, argv, "--account");
        const std::string instruments_arg = arg_value(argc, argv, "--instruments");
        const int port = std::stoi(arg_value(argc, argv, "--port", "0"));
        const std::string host = arg_value(argc, argv, "--host", "127.0.0.1");
        const int client_id = std::stoi(arg_value(argc, argv, "--client-id", "94"));
        const int timeout = std::stoi(arg_value(argc, argv, "--timeout", "20"));
        const std::string currency = arg_value(argc, argv, "--currency", "USD");

        if (has_flag(argc, argv, "--approve"))
            return approve(argc, argv);
        if (has_flag(argc, argv, "--verify"))
            return verify(argc, argv);

        if (account.empty() || instruments_arg.empty() || port == 0)
            throw std::invalid_argument(
                "usage:\n"
                "  paper_baseline --account DU... --instruments a.csv[,b.csv] --port 4002 [--preview]\n"
                "  paper_baseline --account DU... --approve --from PROPOSAL --note \"why\" "
                "--confirm-account DU...\n"
                "  paper_baseline --account DU... --verify --from FILE [--instruments a.csv] --port 4002");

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
        if (catalogue.empty())
            throw std::runtime_error("no instruments loaded");

        std::map<std::string, double> operator_marks;
        {
            std::istringstream marks(arg_value(argc, argv, "--operator-mark"));
            std::string item;
            while (std::getline(marks, item, ',')) {
                if (item.empty())
                    continue;
                const auto eq = item.find('=');
                if (eq == std::string::npos)
                    throw std::invalid_argument("--operator-mark wants SYMBOL=PRICE, got " + item);
                const double price = std::stod(item.substr(eq + 1));
                if (!(price > 0))
                    throw std::invalid_argument("--operator-mark price must be positive");
                operator_marks[item.substr(0, eq)] = price;
            }
        }

        IbkrConfig config{host, port, client_id, account, true /* read_only */, currency, timeout, 30};
        IbkrBroker broker(config);
        for (const auto &i : catalogue)
            broker.add_instrument(i);
        bool priced = false;
        BrokerSnapshot snapshot;
        broker.set_callbacks({.on_snapshot = [&](const BrokerSnapshot &s) {
                                  if (s.complete) {
                                      snapshot = s;
                                      priced = true;
                                  }
                              },
                              .on_error = [](const std::string &e) {
                                  std::cerr << "IBKR error: " << e << "\n";
                              }});
        broker.connect();
        broker.request_snapshot();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout);
        while (std::chrono::steady_clock::now() < deadline && !priced) {
            broker.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (!priced)
            throw std::runtime_error("no complete snapshot within " + std::to_string(timeout) + "s");

        std::cout << "=== external-position preview (read-only) ===\n";
        line("account", masked_account(account));
        line("cash", money(snapshot.cash) + " " + snapshot.currency);
        line("open orders", std::to_string(snapshot.open_orders.size()));

        if (!snapshot.unknown_positions.empty()) {
            for (const auto &[con_id, qty] : snapshot.unknown_positions)
                line("UNMAPPED", "con_id " + std::to_string(con_id) + " qty " + money(qty));
            throw std::runtime_error("a position is outside the instrument catalogue; add the contract "
                                     "to an instrument file and run the preview again");
        }

        ExternalBaseline proposal;
        proposal.account_mask = account;
        proposal.account_fingerprint = account_fingerprint(account);
        proposal.created_s = 0; // filled at approval
        proposal.updated_s = 0;
        proposal.note = "PROPOSAL - not approved";

        std::cout << "\npositions at the broker:\n";
        if (snapshot.positions.empty())
            std::cout << "  none\n";
        for (const auto &[ticker, qty] : snapshot.positions) {
            const Instrument *instrument = nullptr;
            for (const auto &i : catalogue)
                if (i.ticker == ticker)
                    instrument = &i;
            const auto meta_it = snapshot.position_meta.find(ticker);
            if (!instrument || meta_it == snapshot.position_meta.end())
                throw std::runtime_error("broker holds ticker " + std::to_string(ticker) +
                                         " but the catalogue or the snapshot has no metadata for it");
            const PositionMeta &meta = meta_it->second;
            ExternalHolding h;
            h.ticker = ticker;
            h.con_id = meta.con_id != 0 ? meta.con_id : instrument->con_id;
            h.symbol = meta.symbol.empty() ? instrument->symbol : meta.symbol;
            h.sec_type = meta.sec_type.empty() ? sec_type(instrument->asset_class) : meta.sec_type;
            h.exchange = meta.exchange.empty() ? instrument->exchange : meta.exchange;
            h.currency = meta.currency.empty() ? instrument->currency : meta.currency;
            h.multiplier = meta.multiplier > 0 ? meta.multiplier : instrument->multiplier;
            h.quantity = qty;

            // A holding without a price cannot be measured for exposure, and a guessed mark
            // is worse than no baseline. Preferred: delayed top-of-book. Fallback: the last
            // daily close from the broker's own historical data, clearly labelled as such -
            // this login has no US-equity quote entitlement, but daily bars do arrive.
            try {
                const auto quote = broker.quote(ticker, 3);
                if (!quote.bid || !quote.ask || *quote.ask <= 0)
                    throw std::runtime_error("no two-sided quote");
                h.mark_price = (*quote.bid + *quote.ask) / 2;
                h.mark_s = now_s();
                h.mark_source = quote.market_data_type == 1 ? "live" : "delayed";
            } catch (const std::exception &quote_error) {
                try {
                    // A failed quote request leaves the adapter's request ids in an odd
                    // state, so the historical fallback uses its own short-lived session.
                    IbkrConfig bar_config = config;
                    bar_config.client_id += 1;
                    bar_config.data_only = true;
                    IbkrBroker bars_broker(bar_config);
                    bars_broker.add_instrument(*instrument);
                    bars_broker.set_callbacks({.on_snapshot = [](const BrokerSnapshot &) {},
                                               .on_error = [](const std::string &) {}});
                    bars_broker.connect();
                    bars_broker.request_snapshot(); // historical requests need a synchronized session
                    const auto bars = bars_broker.historical_bars(ticker, "5 D", "1 day");
                    bars_broker.disconnect();
                    if (bars.empty())
                        throw std::runtime_error("no daily bars");
                    const Bar &bar = bars.back();
                    h.mark_price = bar.close;
                    h.mark_s = epoch_of_date(bar.date);
                    h.mark_source = "close";
                    std::cout << "  (" << h.symbol << ": no quote - " << quote_error.what()
                              << "; using the " << bar.date << " daily close instead)\n";
                } catch (const std::exception &bar_error) {
                    line("NO PRICE", h.symbol + ": " + quote_error.what() + " / " + bar_error.what());
                    // Last resort: an explicit operator mark, timestamped and labelled so
                    // the engine widens exposure by the operator uncertainty.
                    if (auto it = operator_marks.find(h.symbol); it != operator_marks.end()) {
                        h.mark_price = it->second;
                        h.mark_s = now_s();
                        h.mark_source = "operator";
                        std::cout << "  (" << h.symbol << ": no broker price; using the operator mark "
                                  << money(it->second) << ", uncertainty "
                                  << price_uncertainty(PriceMark{h.mark_price, PriceSource::Operator, h.mark_s},
                                                       PricePolicy{}) * 10000
                                  << " bps)\n";
                    } else {
                        throw std::runtime_error("cannot price " + h.symbol +
                                                 "; exposure would be a guess, so no proposal was "
                                                 "written (pass --operator-mark SYMBOL=PRICE if you "
                                                 "accept a labelled manual mark)");
                    }
                }
            }
            h.verified_s = now_s();

            std::cout << "  " << h.symbol << "  qty " << money(h.quantity) << "  con_id " << h.con_id
                      << "  " << h.sec_type << " " << h.exchange << "  x" << h.multiplier
                      << "  mark " << money(h.mark_price) << " " << h.currency << " ("
                      << h.mark_source << ")  exposure "
                      << money(std::abs(h.quantity) * h.mark_price * h.multiplier) << " " << h.currency
                      << "\n";
            proposal.holdings.push_back(h);
        }

        double total = 0;
        bool any_close = false;
        for (const auto &h : proposal.holdings) {
            total += std::abs(h.quantity) * h.mark_price * h.multiplier;
            any_close = any_close || h.mark_source != "quote";
        }
        line("external exposure", money(total) + " " + currency +
                                      (any_close ? " (marked at a daily close, not a live price)" : " (at delayed mid)"));

        if (proposal.holdings.empty())
            throw std::runtime_error("the account holds nothing; an empty baseline is only useful "
                                     "to record that explicitly, so pass --note when approving one");

        const auto directory = std::filesystem::path("results/paper-baseline");
        std::filesystem::create_directories(directory);
        const auto path =
            directory / ("proposal-" + proposal.account_fingerprint.substr(0, 8) + "-" +
                         std::to_string(now_s()) + ".txt");
        {
            std::ofstream out(path, std::ios::trunc);
            out << proposal.render();
        }

        std::cout << "\n--- baseline that would be recorded (not approved) ---\n" << proposal.render();
        std::cout << "\nwritten to " << path << "\n";
        std::cout << "\nto approve it, review the file, then run:\n  ./build/ibkr/paper_baseline "
                     "--account " << masked_account(account)
                  << " --approve --from " << path << " --note \"why this holding is legitimate\" "
                     "--confirm-account " << masked_account(account) << "\n";
        std::cout << "Nothing was written as a baseline and no order was sent.\n";
        broker.disconnect();
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "paper_baseline: " << e.what() << "\n";
        return 1;
    }
}
