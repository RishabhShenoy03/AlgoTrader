// Deterministic paper-execution tests: scripted broker events, no sockets, no orders.
#include "Execution.hpp"
#include <cmath>
#include <filesystem>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <unistd.h>

using namespace algo;

namespace {
int failures = 0;
int checks = 0;

void check(bool ok, const std::string &what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::cerr << "FAILED: " << what << '\n';
    }
}

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        path = std::filesystem::temp_directory_path() / ("exec-test-" + std::to_string(::getpid()) + "-" +
                                                         std::to_string(counter++));
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    std::string journal() const { return (path / "orders.journal").string(); }
    static inline int counter{};
};

// Broker double: records what the engine asked for, and lets each test script the
// replies exactly (ack, partial, fill, reject, silence, exception).
struct FakeBroker : Broker {
    bool connected{true};
    BrokerCallbacks cb;
    std::vector<Order> submitted;
    std::vector<OrderId> cancelled;
    int adopted{};
    std::function<void(const Order &)> on_submit;
    bool throw_on_cancel{};

    void connect() override { connected = true; }
    void disconnect() override { connected = false; }
    bool ready() const override { return connected; }
    void submit(const Order &o) override {
        submitted.push_back(o);
        if (on_submit)
            on_submit(o);
    }
    void cancel(OrderId id) override {
        cancelled.push_back(id);
        if (throw_on_cancel)
            throw std::runtime_error("socket closed during cancel");
    }
    void request_snapshot() override {}
    void poll() override {}
    void set_callbacks(BrokerCallbacks c) override { cb = std::move(c); }
    void adopt(OrderId, const std::string &) override { ++adopted; }

    void ack(const Order &o) { cb.on_order({o.id, OrderStatus::Submitted, 0, o.quantity, ""}); }
    void partial(const Order &o, double filled, double remaining) {
        cb.on_order({o.id, OrderStatus::PartiallyFilled, filled, remaining, ""});
    }
    void fill(const Order &o, const std::string &exec_id, double qty, double price) {
        cb.on_fill({exec_id, o.id, o.ticker, o.side, qty, price, "2026-12-01T14:30:00Z"});
    }
    void status(const Order &o, OrderStatus s, const std::string &why = {}) {
        cb.on_order({o.id, s, 0, o.quantity, why});
    }
};

ExecLimits limits_for(const std::string &account) {
    ExecLimits l;
    l.allowed_accounts = {account};
    l.max_order_notional = 2000000;
    l.max_outstanding_orders = 2;
    l.ack_timeout_s = 30;
    l.cancel_timeout_s = 30;
    return l;
}

Order buy(double qty = 1, double limit = 0) {
    Order o;
    o.ticker = 1;
    o.side = Side::Buy;
    o.type = limit > 0 ? OrderType::Limit : OrderType::Market;
    if (limit > 0)
        o.limit_price = limit;
    o.quantity = qty;
    o.multiplier = 100; // GC: $100 per point
    return o;
}

BrokerSnapshot snapshot(const std::string &account) {
    BrokerSnapshot s;
    s.account = account;
    s.currency = "USD";
    s.complete = true;
    return s;
}

// ---------------------------------------------------------------- lifecycle

void test_full_fill_round_trip() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    engine.reconcile(snapshot("DU111"), 1000);
    check(engine.healthy(), "engine healthy after clean reconcile");

    broker.on_submit = [&](const Order &o) {
        broker.ack(o);
        broker.fill(o, "exec-1", o.quantity, 4000.0);
        broker.cb.on_commission({"exec-1", 4.25, "USD"});
    };
    const auto r = engine.submit(buy(1, 4000), 3999.5, true, 1001);
    check(r == ExecResult::Submitted, "order accepted");
    const auto o = engine.find("paper-1");
    check(o.has_value(), "order journaled under its client key");
    check(o->status == ExecStatus::Filled, "order filled");
    check(std::abs(engine.position(1) - 1.0) < 1e-9, "position is long one contract");

    // Closing trade realises the move, net of commission.
    broker.on_submit = [&](const Order &t) {
        broker.ack(t);
        broker.fill(t, "exec-2", t.quantity, 4010.0);
        broker.cb.on_commission({"exec-2", 4.25, "USD"});
    };
    Order sell = buy(1, 4010);
    sell.side = Side::Sell;
    check(engine.submit(sell, 4010, true, 1002) == ExecResult::Submitted, "closing order accepted");
    check(std::abs(engine.position(1)) < 1e-9, "position flat after close");
    // (4010 - 4000) * 100 per contract, minus 8.50 of commission.
    check(std::abs(engine.realized_pnl() - (1000.0 - 8.5)) < 1e-6,
          "realised P&L nets commission (" + std::to_string(engine.realized_pnl()) + ")");
}

void test_partial_fills() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    engine.reconcile(snapshot("DU111"), 1000);

    broker.on_submit = [&](const Order &o) {
        broker.ack(o);
        broker.partial(o, 1, 2);
        broker.fill(o, "p1", 1, 4000.0);
        broker.partial(o, 2, 1);
        broker.fill(o, "p2", 1, 4010.0);
        broker.partial(o, 3, 0);
        broker.fill(o, "p3", 1, 4020.0);
    };
    check(engine.submit(buy(3, 4000), 4000, true, 1001) == ExecResult::Submitted, "3-lot accepted");
    const auto o = *engine.find("paper-1");
    check(o.status == ExecStatus::Filled, "partial fills resolve to filled");
    check(std::abs(o.filled - 3) < 1e-9, "all three contracts filled");
    check(std::abs(o.avg_price - 4010.0) < 1e-9,
          "average price is quantity weighted (" + std::to_string(o.avg_price) + ")");
}

void test_rejection_is_terminal_and_not_retried() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    engine.reconcile(snapshot("DU111"), 1000);

    broker.on_submit = [&](const Order &o) { broker.ack(o); broker.status(o, OrderStatus::Rejected, "no margin"); };
    check(engine.submit(buy(1, 4000), 4000, true, 1001) == ExecResult::Submitted, "order sent");
    const auto o = *engine.find("paper-1");
    check(o.status == ExecStatus::Rejected, "rejection recorded");
    check(o.note == "no margin", "rejection reason kept");
    check(is_terminal(o.status), "rejection is terminal");

    Order again = buy(1, 4000);
    again.client_key = "paper-1";
    check(engine.submit(again, 4000, true, 1002) == ExecResult::Duplicate, "rejected key cannot be reused");
    check(broker.submitted.size() == 1, "broker saw exactly one order");
}

void test_cancellation_round_trip() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    engine.reconcile(snapshot("DU111"), 1000);

    broker.on_submit = [&](const Order &o) { broker.ack(o); };
    check(engine.submit(buy(1, 3900), 4000, true, 1001) == ExecResult::Submitted, "resting order sent");
    engine.cancel("paper-1", 1002);
    check(engine.find("paper-1")->status == ExecStatus::CancelPending, "cancel awaits confirmation");
    check(broker.cancelled.size() == 1, "cancel reached the broker");

    Order order = buy(1, 3900);
    order.id = engine.find("paper-1")->order.id;
    broker.status(order, OrderStatus::Cancelled);
    check(engine.find("paper-1")->status == ExecStatus::Cancelled, "broker confirmation closes the order");
    check(engine.healthy(), "engine healthy after a clean cancel");
}

void test_duplicate_submission_blocked() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    engine.reconcile(snapshot("DU111"), 1000);
    broker.on_submit = [&](const Order &o) { broker.ack(o); };

    Order first = buy(1, 4000);
    first.client_key = "strategy-42";
    check(engine.submit(first, 4000, true, 1001) == ExecResult::Submitted, "first submission accepted");
    Order second = buy(1, 4000);
    second.client_key = "strategy-42";
    check(engine.submit(second, 4000, true, 1002) == ExecResult::Duplicate, "same key refused");
    check(broker.submitted.size() == 1, "no second order reached the broker");
}

// ---------------------------------------------------------------- unknown state

void test_missing_acknowledgement_quarantines() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    engine.reconcile(snapshot("DU111"), 1000);
    broker.on_submit = [](const Order &) {}; // silence: no ack ever arrives

    check(engine.submit(buy(1, 4000), 4000, true, 1001) == ExecResult::Submitted, "submit accepted");
    engine.tick(1010);
    check(engine.find("paper-1")->status == ExecStatus::Submitting, "still waiting inside the timeout");
    engine.tick(1040);
    check(engine.find("paper-1")->status == ExecStatus::Quarantined, "unacknowledged order quarantined");
    check(engine.halted(), "unacknowledged order halts the engine");
    check(!engine.healthy(), "unhealthy while quarantined");

    Order again = buy(1, 4000);
    again.client_key = "paper-1";
    check(engine.submit(again, 4000, true, 1041) != ExecResult::Submitted, "no automatic retry");
    check(broker.submitted.size() == 1, "broker still saw exactly one order");
}

void test_submit_exception_is_unknown_not_retried() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    engine.reconcile(snapshot("DU111"), 1000);
    broker.on_submit = [](const Order &) { throw std::runtime_error("socket closed mid-send"); };

    check(engine.submit(buy(1, 4000), 4000, true, 1001) == ExecResult::Failed, "exception surfaces as failure");
    const auto o = *engine.find("paper-1");
    check(o.status == ExecStatus::Quarantined, "outcome unknown, not assumed failed");
    check(o.note.find("socket closed") != std::string::npos, "cause preserved");
    check(engine.halted(), "engine halts on unknown submit outcome");
    check(broker.submitted.size() == 1, "no retry attempted");
}

void test_restart_quarantines_then_reconciles() {
    TempDir dir;
    const auto account = std::string("DU111");
    {
        FakeBroker broker;
        EventJournal journal(dir.journal());
        ExecutionEngine engine(broker, journal, limits_for(account), account);
        engine.open();
        engine.reconcile(snapshot(account), 1000);
        broker.on_submit = [&](const Order &o) { broker.ack(o); };
        check(engine.submit(buy(1, 3900), 4000, true, 1001) == ExecResult::Submitted, "order left working");
        // Process dies here with the order acknowledged but unfilled.
    }
    FakeBroker broker2;
    EventJournal journal2(dir.journal());
    ExecutionEngine engine2(broker2, journal2, limits_for(account), account);
    engine2.open();
    const auto recovered = *engine2.find("paper-1");
    check(recovered.status == ExecStatus::Quarantined,
          "working order becomes quarantined after restart, not resubmitted");
    check(engine2.halted(), "restart starts halted (fail closed)");
    check(broker2.submitted.empty(), "no order resent on restart");

    BrokerSnapshot s = snapshot(account);
    Order working = buy(1, 3900);
    working.client_key = "paper-1";
    working.id = recovered.order.id;
    s.open_orders.push_back({working, OrderStatus::Submitted, 0, 0, 0});
    engine2.reconcile(s, 2000);
    check(broker2.adopted == 1, "order re-adopted at the broker");
    check(engine2.find("paper-1")->status == ExecStatus::Acknowledged, "adopted order is working again");
    check(engine2.healthy(), "engine healthy once reconciled");

    broker2.fill(working, "late-fill", 1, 3900.0);
    check(engine2.find("paper-1")->status == ExecStatus::Filled, "late fill attributed after recovery");
}

void test_external_order_fails_closed() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    Order stranger = buy(1, 4000);
    stranger.client_key = "manual-tws-order";
    s.open_orders.push_back({stranger, OrderStatus::Submitted, 0, 0, 0});
    bool threw = false;
    try {
        engine.reconcile(s, 1000);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "external order refuses reconciliation");
    check(engine.halted(), "external order halts the engine");
    check(engine.submit(buy(1, 4000), 4000, true, 1001) == ExecResult::Blocked, "trading blocked");
}

void test_position_mismatch_fails_closed() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    s.positions[1] = 2; // journal knows nothing about this
    bool threw = false;
    try {
        engine.reconcile(s, 1000);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "unexplained position refuses reconciliation");
    check(engine.halted(), "position mismatch halts the engine");
}

// ---------------------------------------------------------------- risk

void test_outstanding_order_cap() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    auto limits = limits_for("DU111");
    limits.max_outstanding_orders = 1;
    ExecutionEngine engine(broker, journal, limits, "DU111");
    engine.open();
    engine.reconcile(snapshot("DU111"), 1000);
    broker.on_submit = [&](const Order &o) { broker.ack(o); };

    check(engine.submit(buy(1, 4000), 4000, true, 1001) == ExecResult::Submitted, "first order accepted");
    Order second = buy(1, 4000);
    second.ticker = 2;
    check(engine.submit(second, 4000, true, 1002) == ExecResult::Blocked, "outstanding cap blocks a second order");
    check(broker.submitted.size() == 1, "blocked order never reached the broker");
}

void test_notional_and_staleness_and_gate() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    auto limits = limits_for("DU111");
    limits.max_order_notional = 100000; // one GC contract at 4000 is 400k
    ExecutionEngine engine(broker, journal, limits, "DU111");
    engine.open();
    engine.reconcile(snapshot("DU111"), 1000);

    check(engine.submit(buy(1, 4000), 4000, true, 1001) == ExecResult::Blocked, "notional cap blocks");
    check(engine.submit(buy(1, 1500), 1500, true, 1001) == ExecResult::Blocked, "notional cap blocks a 150k order");
    check(engine.submit(buy(1, 500), 500, false, 1001) == ExecResult::Blocked, "stale quote blocks");

    engine.set_risk_gate([](const Order &) -> std::optional<std::string> { return "margin limit"; });
    check(engine.submit(buy(1, 500), 500, true, 1001) == ExecResult::Blocked, "portfolio gate blocks");
    check(engine.block_reason() == "margin limit", "gate reason surfaced: " + engine.block_reason());
    engine.set_risk_gate({});
    check(broker.submitted.empty(), "nothing reached the broker");
}

void test_position_and_gross_limits() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    auto limits = limits_for("DU111");
    limits.max_position_contracts = 1;
    limits.max_gross_notional = 900000;
    ExecutionEngine engine(broker, journal, limits, "DU111");
    engine.open();
    engine.reconcile(snapshot("DU111"), 1000);
    broker.on_submit = [&](const Order &o) { broker.ack(o); broker.fill(o, "f-" + std::to_string(o.id), o.quantity, 4000.0); };

    check(engine.submit(buy(1, 4000), 4000, true, 1001) == ExecResult::Submitted, "one contract accepted");
    check(engine.submit(buy(1, 4000), 4000, true, 1002) == ExecResult::Blocked, "second contract blocked by position cap");
    check(engine.block_reason() == "position size limit", "position reason: " + engine.block_reason());

    // Gross exposure is a separate knob; it is enforced by a second engine on its own journal.
    TempDir dir2;
    FakeBroker broker2;
    EventJournal journal2(dir2.journal());
    auto gross_limits = limits_for("DU111");
    gross_limits.max_gross_notional = 900000; // 400k held + 800k new breaches it
    ExecutionEngine gross_engine(broker2, journal2, gross_limits, "DU111");
    gross_engine.open();
    gross_engine.reconcile(snapshot("DU111"), 1000);
    broker2.on_submit = [&](const Order &o) {
        broker2.ack(o);
        broker2.fill(o, "g-" + std::to_string(o.id), o.quantity, 4000.0);
    };
    check(gross_engine.submit(buy(1, 4000), 4000, true, 1001) == ExecResult::Submitted, "first 400k accepted");
    check(gross_engine.submit(buy(2, 4000), 4000, true, 1002) == ExecResult::Blocked,
          "gross exposure blocks 800k on top of 400k");
    check(gross_engine.block_reason() == "gross exposure limit", "gross reason: " + gross_engine.block_reason());
}

void test_daily_loss_limit_and_kill_switch() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    auto limits = limits_for("DU111");
    limits.max_daily_realized_loss = 500;
    ExecutionEngine engine(broker, journal, limits, "DU111");
    engine.open();
    engine.reconcile(snapshot("DU111"), 1000);

    broker.on_submit = [&](const Order &o) { broker.ack(o); broker.fill(o, "open-1", 1, 4000.0); };
    engine.submit(buy(1, 4000), 4000, true, 1001);
    broker.on_submit = [&](const Order &o) { broker.ack(o); broker.fill(o, "close-1", 1, 3990.0); };
    Order sell = buy(1, 3990);
    sell.side = Side::Sell;
    engine.submit(sell, 3990, true, 1002);
    check(engine.realized_pnl() < -500, "loss booked (" + std::to_string(engine.realized_pnl()) + ")");
    check(engine.submit(buy(1, 4000), 4000, true, 1003) == ExecResult::Blocked, "daily loss limit blocks new orders");

    engine.kill("operator");
    check(engine.halted(), "kill switch halts");
    check(engine.submit(buy(1, 4000), 4000, true, 1004) == ExecResult::Blocked, "killed engine refuses orders");
}

// ---------------------------------------------------------------- account isolation

void test_paper_account_gate() {
    auto throws = [](auto fn) {
        try {
            fn();
        } catch (const std::invalid_argument &) {
            return true;
        }
        return false;
    };
    check(throws([] { require_paper_account("U1234567", {"U1234567"}); }), "live account refused");
    check(throws([] { require_paper_account("DU111", {}); }), "empty allowlist refused");
    check(throws([] { require_paper_account("DU111", {"DU222"}); }), "account outside allowlist refused");
    check(throws([] { require_paper_account("DU111", {"DU111", "U999"}); }),
          "allowlist containing a live id is a configuration error");
    bool ok = true;
    try {
        require_paper_account("DU111", {"DU111"});
    } catch (...) {
        ok = false;
    }
    check(ok, "explicit paper allowlist accepted");

    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    bool ctor_threw = false;
    try {
        ExecutionEngine engine(broker, journal, limits_for("DU999"), "DU111");
    } catch (const std::invalid_argument &) {
        ctor_threw = true;
    }
    check(ctor_threw, "engine refuses an account that is not allowlisted");
}

void test_commission_before_execution_does_not_halt() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    engine.reconcile(snapshot("DU111"), 1000);
    broker.on_submit = [&](const Order &o) {
        broker.cb.on_commission({"exec-late", 2.5, "USD"}); // arrives before the execution
        broker.ack(o);
        broker.fill(o, "exec-late", 1, 4000.0);
    };
    check(engine.submit(buy(1, 4000), 4000, true, 1001) == ExecResult::Submitted, "order accepted");
    check(!engine.halted(), "early commission report does not halt the engine");
    check(std::abs(engine.realized_pnl() + 2.5) < 1e-9, "commission attributed after the fill");
}

void test_journal_survives_restart_with_fills() {
    TempDir dir;
    const auto account = std::string("DU111");
    std::string key;
    {
        FakeBroker broker;
        EventJournal journal(dir.journal());
        ExecutionEngine engine(broker, journal, limits_for(account), account);
        engine.open();
        engine.reconcile(snapshot(account), 1000);
        broker.on_submit = [&](const Order &o) {
            broker.ack(o);
            broker.fill(o, "replay-1", 1, 4025.0);
        };
        engine.submit(buy(1, 4025), 4025, true, 1001);
        key = "paper-1";
    }
    FakeBroker broker2;
    EventJournal journal2(dir.journal());
    ExecutionEngine engine2(broker2, journal2, limits_for(account), account);
    engine2.open();
    const auto o = *engine2.find(key);
    check(o.status == ExecStatus::Filled, "filled order replays as filled");
    check(std::abs(o.avg_price - 4025.0) < 1e-9, "fill price replays");
    check(std::abs(engine2.position(1) - 1.0) < 1e-9, "position rebuilds from the journal");
    check(broker2.submitted.empty(), "replay never resubmits");
}

void run(const char *name, void (*fn)()) {
    try {
        fn();
    } catch (const std::exception &e) {
        ++failures;
        std::cerr << "FAILED: " << name << " threw: " << e.what() << '\n';
    }
}

} // namespace

int main() {
    run("full_fill_round_trip", test_full_fill_round_trip);
    run("partial_fills", test_partial_fills);
    run("rejection", test_rejection_is_terminal_and_not_retried);
    run("cancellation", test_cancellation_round_trip);
    run("duplicate_submission", test_duplicate_submission_blocked);
    run("missing_acknowledgement", test_missing_acknowledgement_quarantines);
    run("submit_exception", test_submit_exception_is_unknown_not_retried);
    run("restart_recovery", test_restart_quarantines_then_reconciles);
    run("external_order", test_external_order_fails_closed);
    run("position_mismatch", test_position_mismatch_fails_closed);
    run("outstanding_cap", test_outstanding_order_cap);
    run("notional_stale_gate", test_notional_and_staleness_and_gate);
    run("position_gross", test_position_and_gross_limits);
    run("daily_loss_kill", test_daily_loss_limit_and_kill_switch);
    run("paper_account_gate", test_paper_account_gate);
    run("commission_ordering", test_commission_before_execution_does_not_halt);
    run("journal_replay", test_journal_survives_restart_with_fills);

    if (failures) {
        std::cerr << failures << " execution check(s) failed (" << checks << " run)\n";
        return 1;
    }
    std::cout << "Paper execution: lifecycle, idempotency, timeouts, recovery, risk and "
                 "account isolation passed ("
              << checks << " checks)\n";
    return 0;
}
