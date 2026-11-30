// Deterministic paper-execution tests: scripted broker events, no sockets, no orders.
#include "Execution.hpp"
#include "Instrument.hpp"
#include <cmath>
#include <filesystem>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <map>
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
    bool adopt_fails{};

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
    void adopt(OrderId local_id, const std::string &client_key) override {
        if (adopt_fails)
            throw std::runtime_error("cannot adopt " + client_key + ": not in broker open orders");
        ++adopted;
        adopted_ids[client_key] = local_id;
    }
    std::map<std::string, OrderId> adopted_ids;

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

// Epoch seconds with known ET meaning (computed from the tz database):
//   1796022000 = 2026-11-30 02:00 ET  -> trading day 2026-11-29 (session opened Sunday)
//   1796081400 = 2026-11-30 18:30 ET  -> trading day 2026-11-30 (next session)
//   1796223600 = 2026-12-02 10:00 ET  -> trading day 2026-12-01
constexpr std::int64_t kMonEarly = 1796022000;
constexpr std::int64_t kMonEvening = 1796081400;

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

void test_unmapped_broker_position_fails_closed() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    s.unknown_positions[265598] = 1; // a holding the catalogue cannot name
    bool threw = false;
    try {
        engine.reconcile(s, 1000);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "an unmapped position refuses reconciliation");
    check(engine.halted(), "unmapped position halts the engine");
    check(engine.halt_reason().find("265598") != std::string::npos,
          "the con_id is named in the halt reason: " + engine.halt_reason());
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

void test_restart_with_partial_fill() {
    TempDir dir;
    const auto account = std::string("DU111");
    std::int64_t id = 0;
    {
        FakeBroker broker;
        EventJournal journal(dir.journal());
        ExecutionEngine engine(broker, journal, limits_for(account), account);
        std::int64_t clock = kMonEarly;
        engine.set_clock([&] { return clock; });
        engine.open();
        engine.reconcile(snapshot(account), clock);
        broker.on_submit = [&](const Order &o) {
            broker.ack(o);
            broker.partial(o, 1, 2);
            broker.fill(o, "pf-1", 1, 4000.0); // one of three contracts
        };
        engine.submit(buy(3, 4000), 4000, true, clock);
        id = engine.find("paper-1")->order.id;
    }
    FakeBroker broker2;
    EventJournal journal2(dir.journal());
    ExecutionEngine engine2(broker2, journal2, limits_for(account), account);
    std::int64_t clock = kMonEarly + 30;
    engine2.set_clock([&] { return clock; });
    engine2.open();
    check(engine2.find("paper-1")->status == ExecStatus::Quarantined, "partially filled order quarantined after restart");
    check(std::abs(engine2.position(1) - 1.0) < 1e-9, "one filled contract is remembered");

    BrokerSnapshot s = snapshot(account);
    Order working = buy(3, 4000);
    working.client_key = "paper-1";
    working.id = id;
    s.positions[1] = 1; // one contract is really held
    s.open_orders.push_back({working, OrderStatus::PartiallyFilled, 1, 2, 0});
    engine2.reconcile(s, clock);
    check(engine2.find("paper-1")->status == ExecStatus::PartiallyFilled, "adopted as partially filled");
    check(engine2.healthy(), "healthy again once reconciled");
    broker2.fill(working, "pf-2", 1, 4000.0);
    check(engine2.find("paper-1")->filled == 2.0, "remaining fill attributed after adoption");
}

void test_restart_with_cancel_pending() {
    TempDir dir;
    const auto account = std::string("DU111");
    std::int64_t id = 0;
    {
        FakeBroker broker;
        EventJournal journal(dir.journal());
        ExecutionEngine engine(broker, journal, limits_for(account), account);
        std::int64_t clock = kMonEarly;
        engine.set_clock([&] { return clock; });
        engine.open();
        engine.reconcile(snapshot(account), clock);
        broker.on_submit = [&](const Order &o) { broker.ack(o); };
        engine.submit(buy(1, 3900), 4000, true, clock);
        engine.cancel("paper-1", clock + 1);
        id = engine.find("paper-1")->order.id;
    }
    FakeBroker broker2;
    EventJournal journal2(dir.journal());
    ExecutionEngine engine2(broker2, journal2, limits_for(account), account);
    std::int64_t clock = kMonEarly + 30;
    engine2.set_clock([&] { return clock; });
    engine2.open();
    check(engine2.find("paper-1")->status == ExecStatus::Quarantined,
          "unconfirmed cancel is quarantined after restart, not assumed cancelled");

    BrokerSnapshot s = snapshot(account);
    Order working = buy(1, 3900);
    working.client_key = "paper-1";
    working.id = id;
    s.open_orders.push_back({working, OrderStatus::PendingCancel, 0, 1, 0});
    engine2.reconcile(s, clock);
    check(engine2.find("paper-1")->status == ExecStatus::Acknowledged, "order still working at the broker");
    broker2.status(working, OrderStatus::Cancelled);
    check(engine2.find("paper-1")->status == ExecStatus::Cancelled, "late cancel confirmation closes it");
}

void test_delayed_acknowledgement_after_timeout() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    std::int64_t clock = kMonEarly;
    engine.set_clock([&] { return clock; });
    engine.open();
    engine.reconcile(snapshot("DU111"), clock);

    Order sent = buy(1, 3900);
    sent.client_key = "slow-1";
    broker.on_submit = [](const Order &) {}; // no ack inside the window
    engine.submit(sent, 4000, true, clock);
    engine.tick(clock + 31);
    check(engine.find("slow-1")->status == ExecStatus::Quarantined, "timeout quarantines, it does not reject");
    check(engine.halted(), "halted after the timeout");

    // The acknowledgement finally arrives.
    sent.id = engine.find("slow-1")->order.id;
    broker.ack(sent);
    check(engine.find("slow-1")->status == ExecStatus::Acknowledged,
          "a late ack re-establishes the state instead of leaving it unknown");
    check(engine.halted(), "the halt stays until an operator resumes");
    engine.resume();
    check(!engine.halted(), "resume clears the halt now that the order is known");
}

void test_fill_before_acknowledgement() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    std::int64_t clock = kMonEarly;
    engine.set_clock([&] { return clock; });
    engine.open();
    engine.reconcile(snapshot("DU111"), clock);
    broker.on_submit = [&](const Order &o) {
        broker.fill(o, "early-fill", o.quantity, 4000.0); // execution before any status
        broker.ack(o);
    };
    check(engine.submit(buy(1, 4000), 4000, true, clock) == ExecResult::Submitted, "order sent");
    const auto o = *engine.find("paper-1");
    check(o.status == ExecStatus::Filled, "fill alone completes the order");
    check(o.filled == 1.0, "quantity booked once");
}

void test_adopt_failure_fails_closed() {
    TempDir dir;
    const auto account = std::string("DU111");
    std::int64_t id = 0;
    {
        FakeBroker broker;
        EventJournal journal(dir.journal());
        ExecutionEngine engine(broker, journal, limits_for(account), account);
        std::int64_t clock = kMonEarly;
        engine.set_clock([&] { return clock; });
        engine.open();
        engine.reconcile(snapshot(account), clock);
        broker.on_submit = [&](const Order &o) { broker.ack(o); };
        engine.submit(buy(1, 3900), 4000, true, clock);
        id = engine.find("paper-1")->order.id;
    }
    FakeBroker broker2;
    broker2.adopt_fails = true;
    EventJournal journal2(dir.journal());
    ExecutionEngine engine2(broker2, journal2, limits_for(account), account);
    std::int64_t clock = kMonEarly + 30;
    engine2.set_clock([&] { return clock; });
    engine2.open();
    BrokerSnapshot s = snapshot(account);
    Order working = buy(1, 3900);
    working.client_key = "paper-1";
    working.id = id;
    s.open_orders.push_back({working, OrderStatus::Submitted, 0, 1, 0});
    bool threw = false;
    try {
        engine2.reconcile(s, clock);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "an orderRef that cannot be matched fails reconciliation");
    check(engine2.halted(), "unmatched orderRef halts the engine");
    check(engine2.submit(buy(1, 4000), 4000, true, clock) == ExecResult::Blocked, "no trading without a matched order");
}

void test_broker_reports_more_filled_than_booked() {
    TempDir dir;
    const auto account = std::string("DU111");
    std::int64_t id = 0;
    {
        FakeBroker broker;
        EventJournal journal(dir.journal());
        ExecutionEngine engine(broker, journal, limits_for(account), account);
        std::int64_t clock = kMonEarly;
        engine.set_clock([&] { return clock; });
        engine.open();
        engine.reconcile(snapshot(account), clock);
        broker.on_submit = [&](const Order &o) { broker.ack(o); broker.fill(o, "half", 1, 4000.0); };
        engine.submit(buy(2, 4000), 4000, true, clock);
        id = engine.find("paper-1")->order.id;
    }
    FakeBroker broker2;
    EventJournal journal2(dir.journal());
    ExecutionEngine engine2(broker2, journal2, limits_for(account), account);
    std::int64_t clock = kMonEarly + 30;
    engine2.set_clock([&] { return clock; });
    engine2.open();
    BrokerSnapshot s = snapshot(account);
    Order working = buy(2, 4000);
    working.client_key = "paper-1";
    working.id = id;
    s.open_orders.push_back({working, OrderStatus::PartiallyFilled, 2, 0, 0}); // both filled, one execution
    bool threw = false;
    try {
        engine2.reconcile(s, clock);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "a snapshot claiming more fills than booked executions is refused");
    check(engine2.find("paper-1")->filled == 1.0, "booked quantity is not overwritten from the snapshot");
    check(engine2.halted(), "missing execution halts the engine");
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

void test_daily_loss_within_day_and_rollover() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    auto limits = limits_for("DU111");
    limits.max_daily_realized_loss = 500;
    ExecutionEngine engine(broker, journal, limits, "DU111");
    std::int64_t clock = kMonEarly;
    engine.set_clock([&] { return clock; });
    engine.open();
    engine.reconcile(snapshot("DU111"), clock);

    broker.on_submit = [&](const Order &o) { broker.ack(o); broker.fill(o, "d-open", 1, 4000.0); };
    engine.submit(buy(1, 4000), 4000, true, clock);
    broker.on_submit = [&](const Order &o) { broker.ack(o); broker.fill(o, "d-close", 1, 3990.0); };
    Order sell = buy(1, 3990);
    sell.side = Side::Sell;
    engine.submit(sell, 3990, true, clock);

    check(engine.realized_pnl() < -900, "loss booked overall");
    check(engine.realized_today(clock) < -900, "loss attributed to the trading day");
    check(engine.trading_day() == "2026-11-29", "trading day is the session open date: " + engine.trading_day());
    check(engine.submit(buy(1, 4000), 4000, true, clock) == ExecResult::Blocked,
          "daily loss limit blocks further orders the same day");
    check(engine.block_reason() == "daily realised loss limit", "reason: " + engine.block_reason());

    // Same session, a later instant inside it: still the same trading day.
    check(trading_day_key(1796050800) == "2026-11-29", "10:00 ET is still the same trading day");
    // The 17:00-18:00 break still belongs to the session that just closed; 18:00 opens the next one.
    check(trading_day_key(1796165940) == "2026-11-30", "17:59 ET belongs to the session that opened 11-30");
    check(trading_day_key(1796081400) == "2026-11-30", "18:30 ET opens the 11-30 trading day");

    clock = kMonEvening; // new session -> new trading day
    check(engine.realized_today(clock) == 0, "daily counter resets at the session boundary");
    check(engine.submit(buy(1, 4000), 4000, true, clock) == ExecResult::Submitted,
          "the new trading day permits trading again");

    engine.kill("operator");
    check(engine.halted(), "kill switch halts");
    check(engine.submit(buy(1, 4000), 4000, true, clock) == ExecResult::Blocked, "killed engine refuses orders");
}

void test_daily_loss_survives_restart() {
    TempDir dir;
    const auto account = std::string("DU111");
    {
        FakeBroker broker;
        EventJournal journal(dir.journal());
        auto limits = limits_for(account);
        limits.max_daily_realized_loss = 500;
        ExecutionEngine engine(broker, journal, limits, account);
        std::int64_t clock = kMonEarly;
        engine.set_clock([&] { return clock; });
        engine.open();
        engine.reconcile(snapshot(account), clock);
        broker.on_submit = [&](const Order &o) { broker.ack(o); broker.fill(o, "r-open", 1, 4000.0); };
        engine.submit(buy(1, 4000), 4000, true, clock);
        broker.on_submit = [&](const Order &o) { broker.ack(o); broker.fill(o, "r-close", 1, 3990.0); };
        Order sell = buy(1, 3990);
        sell.side = Side::Sell;
        engine.submit(sell, 3990, true, clock);
        check(engine.realized_today(clock) < -900, "loss recorded before shutdown");
    }
    FakeBroker broker2;
    EventJournal journal2(dir.journal());
    auto limits = limits_for(account);
    limits.max_daily_realized_loss = 500;
    ExecutionEngine engine2(broker2, journal2, limits, account);
    std::int64_t clock = kMonEarly + 60; // still the same trading day
    engine2.set_clock([&] { return clock; });
    engine2.open();
    check(engine2.realized_today(clock) < -900, "daily loss is rebuilt from the journal after restart");
    engine2.reconcile(snapshot(account), clock);
    check(engine2.submit(buy(1, 4000), 4000, true, clock) == ExecResult::Blocked,
          "a restart cannot reset the daily loss limit");
    check(engine2.block_reason() == "daily realised loss limit", "reason after restart: " + engine2.block_reason());
}

void test_commission_ordering_and_corrections() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    std::int64_t clock = kMonEarly;
    engine.set_clock([&] { return clock; });
    engine.open();
    engine.reconcile(snapshot("DU111"), clock);

    // Commission arrives first, then the execution, then a correction.
    broker.on_submit = [&](const Order &o) {
        broker.cb.on_commission({"e1", 3.0, "USD"});
        broker.ack(o);
        broker.fill(o, "e1", 1, 4000.0);
        broker.cb.on_commission({"e1", 4.5, "USD"});
    };
    engine.submit(buy(1, 4000), 4000, true, clock);
    check(std::abs(engine.realized_today(clock) + 4.5) < 1e-9,
          "commission counted once, at the execution's trading day: " + std::to_string(engine.realized_today(clock)));
    check(!engine.halted(), "early and corrected commissions do not halt");
}

void test_duplicate_fill_is_counted_once() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    std::int64_t clock = kMonEarly;
    engine.set_clock([&] { return clock; });
    engine.open();
    engine.reconcile(snapshot("DU111"), clock);

    broker.on_submit = [&](const Order &o) {
        broker.ack(o);
        broker.fill(o, "dup", 1, 4000.0);
        broker.fill(o, "dup", 1, 4000.0); // same execution id repeated
    };
    engine.submit(buy(1, 4000), 4000, true, clock);
    check(std::abs(engine.position(1) - 1.0) < 1e-9, "duplicate execution does not double the position");
    check(engine.find("paper-1")->filled == 1.0, "duplicate execution does not double the filled quantity");
}

void test_incomplete_journal_fails_closed() {
    TempDir dir;
    {
        // A journal that claims a fill whose execution record never landed.
        EventJournal journal(dir.journal());
        journal.open();
        journal.append({0, "1796022000", "exec_intent", "manual-1|1|buy|limit|1|4000|100|1796022000|7"});
        journal.append({0, "1796022000", "exec_status", "manual-1|4|1|4000|"});
    }
    FakeBroker broker;
    EventJournal journal2(dir.journal());
    ExecutionEngine engine(broker, journal2, limits_for("DU111"), "DU111");
    engine.open();
    check(engine.halted(), "inconsistent journal halts the engine");
    const auto o = *engine.find("manual-1");
    check(o.status == ExecStatus::Quarantined, "order with a missing execution is quarantined");
    check(engine.submit(buy(1, 4000), 4000, true, kMonEarly) == ExecResult::Blocked, "no trading from a broken journal");
}

void test_check_preview_is_side_effect_free() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    auto limits = limits_for("DU111");
    limits.max_daily_realized_loss = 500;
    ExecutionEngine engine(broker, journal, limits, "DU111");
    std::int64_t clock = kMonEarly;
    engine.set_clock([&] { return clock; });
    engine.open();
    engine.reconcile(snapshot("DU111"), clock);

    const auto verdict = engine.check(buy(1, 4000), 4000, true, clock);
    check(verdict.allowed, "preview approves a valid order");
    check(std::abs(verdict.notional - 400000) < 1e-6, "preview reports notional in currency units");
    check(verdict.trading_day == "2026-11-29", "preview reports the trading day");
    check(engine.orders().empty(), "preview journals nothing");
    check(broker.submitted.empty(), "preview sends nothing");

    const auto too_big = engine.check(buy(10, 4000), 4000, true, clock);
    check(!too_big.allowed && too_big.reason == "order notional limit", "preview reports the blocking limit");
}

// ---------------------------------------------------------------- account isolation

Instrument gc_contract() {
    Instrument i;
    i.ticker = 1;
    i.symbol = "GC";
    i.asset_class = AssetClass::Future;
    i.currency = "USD";
    i.multiplier = 100;      // $100 per point
    i.lot_size = 1;
    i.tick_size = 0.1;
    i.initial_margin = 15000;
    i.expiry = "2027-02-24";
    i.exchange = "COMEX";
    i.con_id = 765079322;
    return i;
}

void test_futures_contract_gate() {
    auto accepted = [](const Instrument &i, const std::string &currency = "USD",
                       const std::string &exchange = "COMEX") {
        try {
            require_executable_contract(i, currency, exchange);
        } catch (const std::invalid_argument &) {
            return false;
        }
        return true;
    };
    check(accepted(gc_contract()), "complete GC metadata is accepted");

    auto broken = gc_contract();
    broken.multiplier = 0;
    check(!accepted(broken), "zero multiplier rejected");
    broken = gc_contract();
    broken.multiplier = 1; // the dangerous default: a 400k contract looks like 4k
    bool mismatch = false;
    try {
        require_executable_contract(broken, "USD", "COMEX", 100);
    } catch (const std::invalid_argument &) {
        mismatch = true;
    }
    check(mismatch, "multiplier that disagrees with the broker's value is rejected");
    broken = gc_contract();
    broken.tick_size = 0;
    check(!accepted(broken), "missing tick size rejected");
    broken = gc_contract();
    broken.currency = "EUR";
    check(!accepted(broken), "currency mismatch rejected");
    broken = gc_contract();
    broken.exchange = "NYMEX";
    check(!accepted(broken), "exchange mismatch rejected");
    broken = gc_contract();
    broken.initial_margin = 0;
    check(!accepted(broken), "missing margin assumption rejected");
    broken = gc_contract();
    broken.con_id = 0;
    check(!accepted(broken), "unresolved con_id rejected");
    broken = gc_contract();
    broken.expiry.clear();
    check(!accepted(broken), "missing expiry rejected");

    check(is_tick_aligned(3727.4, 0.1), "tick-aligned price accepted");
    check(!is_tick_aligned(3727.45, 0.1), "sub-tick price rejected");
    check(!is_tick_aligned(0, 0.1), "zero price rejected");
}

void test_futures_notional_uses_multiplier() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    auto limits = limits_for("DU111");
    limits.max_order_notional = 50000; // a single GC contract is ~400k
    ExecutionEngine engine(broker, journal, limits, "DU111");
    std::int64_t clock = kMonEarly;
    engine.set_clock([&] { return clock; });
    engine.open();
    engine.reconcile(snapshot("DU111"), clock);

    Order futures = buy(1, 4000);
    futures.multiplier = gc_contract().multiplier;
    const auto verdict = engine.check(futures, 4000, true, clock);
    check(!verdict.allowed, "one GC contract breaches a 50k order limit");
    check(std::abs(verdict.notional - 400000) < 1e-6,
          "notional is price x quantity x multiplier: " + std::to_string(verdict.notional));
    check(verdict.reason == "order notional limit", "reason: " + verdict.reason);

    Order stock = buy(100, 400);
    stock.multiplier = 1;
    check(engine.check(stock, 400, true, clock).allowed, "100 shares at 400 = 40k is under the 50k cap");
    Order small = buy(10, 400);
    small.multiplier = 1;
    check(engine.check(small, 400, true, clock).allowed, "a 4k order passes");
}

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
    run("restart_partial", test_restart_with_partial_fill);
    run("restart_cancel_pending", test_restart_with_cancel_pending);
    run("delayed_ack", test_delayed_acknowledgement_after_timeout);
    run("fill_before_ack", test_fill_before_acknowledgement);
    run("adopt_failure", test_adopt_failure_fails_closed);
    run("unbooked_fill", test_broker_reports_more_filled_than_booked);
    run("external_order", test_external_order_fails_closed);
    run("unmapped_position", test_unmapped_broker_position_fails_closed);
    run("position_mismatch", test_position_mismatch_fails_closed);
    run("outstanding_cap", test_outstanding_order_cap);
    run("notional_stale_gate", test_notional_and_staleness_and_gate);
    run("position_gross", test_position_and_gross_limits);
    run("daily_loss_rollover", test_daily_loss_within_day_and_rollover);
    run("daily_loss_restart", test_daily_loss_survives_restart);
    run("commission_ordering", test_commission_ordering_and_corrections);
    run("duplicate_fill", test_duplicate_fill_is_counted_once);
    run("incomplete_journal", test_incomplete_journal_fails_closed);
    run("check_preview", test_check_preview_is_side_effect_free);
    run("futures_contract_gate", test_futures_contract_gate);
    run("futures_notional", test_futures_notional_uses_multiplier);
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
