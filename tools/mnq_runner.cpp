// MNQ paper runner — read-only wiring tick. READ-ONLY BY CONSTRUCTION.
//
// Connects the runner to the journal, ExecutionEngine and IbkrBroker so a restart can be checked
// against the account: the engine replays the journal and reconciles against one snapshot
// (positions and open orders are adopted, anything unexplained halts), then the runner recovers
// the position and reports whether the broker still holds its stop. It never submits, cancels
// or modifies anything: the adapter is built with read_only = true and there is no option that
// clears it. Arming and submission live in PaperTrader, which is constructed here only to reach
// its engine, and whose config is left disarmed.
//
// The order path itself (entry, fills, stop, target, flatten) is covered by paper_runner_tests
// against the fake broker.
#include "IbkrBroker.hpp"
#include "Instrument.hpp"
#include "PaperRunner.hpp"
#include <chrono>
#include <ctime>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>

using namespace algo;
using namespace algo::paper;

namespace {

std::int64_t now_s() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string arg(int argc, char **argv, const std::string &key, const std::string &fallback = {}) {
    for (int i = 1; i + 1 < argc; ++i)
        if (key == argv[i])
            return argv[i + 1];
    return fallback;
}

std::string masked(const std::string &account) {
    if (account.size() <= 4)
        return "****";
    return account.substr(0, 2) + std::string(account.size() - 4, '*') + account.substr(account.size() - 2);
}

} // namespace

int main(int argc, char **argv) {
    const std::string config_path = arg(argc, argv, "--config");
    const std::string journal_path = arg(argc, argv, "--journal");
    const std::string account = arg(argc, argv, "--account");
    const std::string instruments = arg(argc, argv, "--instruments");
    const int port = std::stoi(arg(argc, argv, "--port", "4002"));
    const int client_id = std::stoi(arg(argc, argv, "--client-id", "97"));
    const std::string host = arg(argc, argv, "--host", "127.0.0.1");
    const std::string session = arg(argc, argv, "--session", "");
    const std::string audit = arg(argc, argv, "--audit", "");
    const int wait_s = std::stoi(arg(argc, argv, "--wait", "20"));
    const std::string baseline_path = arg(argc, argv, "--baseline", "");
    const std::string close_ct = arg(argc, argv, "--close-ct", "16:00");
    const std::string flatten_ct = arg(argc, argv, "--flatten-ct", "15:09");
    if (config_path.empty() || journal_path.empty() || account.empty() || session.empty()) {
        std::cerr << "usage: mnq_runner --config FILE --journal FILE --account DU... --session YYYY-MM-DD\n"
                     "                  --instruments a.csv[,b.csv] [--port N] [--client-id N] [--host H]\n"
                     "                  [--audit FILE] [--baseline FILE] [--deadline EPOCH] [--close EPOCH]\n"
                     "                  [--wait S]\n"
                     "read-only: reconciles the journal against one snapshot and reports the runner state.\n";
        return 2;
    }
    const TrialConfig cfg = load_trial_config(config_path);
    std::vector<Instrument> catalogue;
    {
        std::istringstream files(instruments);
        std::string f;
        while (std::getline(files, f, ','))
            if (!f.empty())
                for (const auto &i : load_instruments(f))
                    catalogue.push_back(i);
    }
    if (catalogue.empty()) {
        std::cerr << "no instruments loaded; pass --instruments\n";
        return 2;
    }
    const auto &inst = catalogue.front();
    const std::int64_t now = now_s();
    // Session times are exchange-local (America/Chicago) and converted with the DST rule; a
    // fixed UTC window would be an hour wrong for half the year.
    const std::int64_t close_utc = std::stoll(arg(argc, argv, "--close", std::to_string(
        session.size() == 10 ? utc_from_ct(session, close_ct) : now + 4 * 3600)));
    std::int64_t deadline_utc = std::stoll(arg(argc, argv, "--deadline", "0"));
    if (deadline_utc == 0)
        deadline_utc = session.size() == 10 ? utc_from_ct(session, flatten_ct) : close_utc - 51 * 60;

    IbkrConfig ic{host, port, client_id, account, true /* read_only, no override */, cfg.currency,
                  std::max(15, wait_s), 30};
    IbkrBroker broker(ic);
    for (const auto &i : catalogue)
        broker.add_instrument(i);

    ExecLimits limits;
    limits.allowed_accounts = {account};
    limits.max_order_notional = cfg.max_order_notional > 0 ? cfg.max_order_notional : 70000;
    limits.max_position_contracts = cfg.max_position_contracts > 0 ? cfg.max_position_contracts : 1;
    limits.max_outstanding_orders = 4;
    limits.max_daily_realized_loss = cfg.max_daily_loss > 0 ? cfg.max_daily_loss : 300;
    limits.include_unrealized_in_daily_loss = true;

    EventJournal journal(journal_path);
    PaperTrader trader(broker, journal, limits, cfg, account, audit.empty() ? journal_path + ".audit.jsonl" : audit);
    if (!baseline_path.empty()) {
        // Operator-approved baseline only: load_baseline() verifies checksum, account, age and
        // metadata, and refuses anything else. This tool never approves or edits a baseline.
        try {
            trader.engine().set_external_baseline(
                load_baseline(baseline_path, account, now, limits.max_external_baseline_age_s));
            std::cout << "baseline: loaded " << baseline_path << "\n";
        } catch (const std::exception &e) {
            std::cout << "baseline: REFUSED " << baseline_path << " (" << e.what() << ")\n"
                      << "an unapproved or stale proposal is not usable; approve it with paper_baseline first\n";
            return 3;
        }
    }

    std::cout << "=== mnq_runner (read-only wiring tick) ===\n";
    std::cout << "account " << masked(account) << "  port " << port << "  client_id " << client_id << "\n";
    std::cout << "config armed: " << (cfg.armed ? "yes" : "no")
              << "  adapter read_only: yes (submission refused by the adapter)\n";
    std::cout << "contract: " << inst.symbol << " con_id " << cfg.con_id << " multiplier " << inst.multiplier
              << " tick " << inst.tick_size << "\n";
    std::cout << "session " << session << "  deadline_utc " << deadline_utc << "  close_utc " << close_utc
              << "  CT offset now " << chicago_offset_s(now) / 3600 << " h\n";
    std::cout << "entry window: "
              << (cfg.use_exchange_time ? cfg.window_start_ct + "-" + cfg.window_end_ct + " CT (America/Chicago, DST-aware)"
                                        : cfg.window_start_utc + "-" + cfg.window_end_utc + " UTC") << "\n";

    trader.open();
    broker.connect();
    broker.request_snapshot();
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(wait_s);
    while (std::chrono::steady_clock::now() < until && trader.engine().halted())
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    broker.poll();

    std::cout << "reconciled: " << (trader.engine().halted() ? "NO" : "yes") << "\n";
    if (trader.engine().halted())
        std::cout << "halt: " << trader.engine().halt_reason() << "\n";
    std::cout << "position: " << trader.position() << "  open orders: " << trader.engine().orders().size()
              << " journaled\n";
    for (const auto &o : trader.engine().orders())
        std::cout << "  " << o.order.client_key << " " << to_string(o.status) << " filled " << o.filled
                  << " of " << o.order.quantity << "\n";
    if (trader.engine().reconciliation_required())
        std::cout << "RECONCILIATION REQUIRED: " << trader.engine().reconciliation_reason() << "\n";

    Runner runner(trader, cfg, RunnerRules{}, session, deadline_utc, close_utc,
                  audit.empty() ? journal_path + ".audit.jsonl" : audit);
    runner.recover(now);
    std::cout << "runner: phase " << static_cast<int>(runner.phase()) << " (" << runner.note() << ")"
              << "  stop_key " << (runner.stop_key().empty() ? "none" : runner.stop_key()) << "\n";
    if (runner.halted())
        std::cout << "runner halt: " << runner.halt_reason() << "\n";
    std::cout << "no order was submitted, modified or cancelled by this tool.\n";
    broker.disconnect();
    return trader.engine().halted() ? 1 : 0;
}
