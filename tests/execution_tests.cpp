// Deterministic paper-execution tests: scripted broker events, no sockets, no orders.
#include "Execution.hpp"
#include "PriceSource.hpp"
#include "Instrument.hpp"
#include <cmath>
#include <filesystem>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <map>
#include <fstream>
#include <sstream>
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
    // The engine rejects a cumulative figure that goes backwards, so a status that follows a
    // partial fill has to carry it.
    void status_with_fill(const Order &o, OrderStatus s, double filled, const std::string &why = {}) {
        cb.on_order({o.id, s, filled, o.quantity - filled, why});
    }
};

// Epoch seconds with known ET meaning (computed from the tz database). The key is the CME
// trade date: a session that opens at 18:00 ET belongs to the next calendar day, so an
// instant on a Monday afternoon is trade date Monday.
//   1796022000 = 2026-11-30 02:00 ET  -> trade date 2026-11-30 (session opened Sunday 18:00)
//   1796081400 = 2026-11-30 18:30 ET  -> trade date 2026-12-01 (Tuesday's session)
//   1796223600 = 2026-12-02 10:00 ET  -> trade date 2026-12-02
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
    s.executions_complete = true; // a snapshot without an execution history is not usable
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
    check(gross_engine.block_reason() == "strategy gross exposure limit", "gross reason: " + gross_engine.block_reason());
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
    check(engine.trading_day() == "2026-11-30", "trading day is the CME trade date: " + engine.trading_day());
    check(engine.submit(buy(1, 4000), 4000, true, clock) == ExecResult::Blocked,
          "daily loss limit blocks further orders the same day");
    check(engine.block_reason() == "daily realised loss limit", "reason: " + engine.block_reason());

    // Same session, a later instant inside it: still the same trading day.
    check(trading_day_key(1796050800) == "2026-11-30", "10:00 ET is still the same trade date");
    // The 17:00-18:00 break still belongs to the session that just closed; 18:00 opens the next one.
    check(trading_day_key(1796165940) == "2026-12-01", "17:59 ET Tuesday is still trade date Tuesday");
    check(trading_day_key(1796081400) == "2026-12-01", "18:30 ET Monday already belongs to Tuesday's session");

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
    check(verdict.trading_day == "2026-11-30", "preview reports the trading day");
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

// ------------------------------------------------- external positions (Phase 2/3/4)

constexpr long kAaplConId = 265598;

ExternalHolding aapl_holding(double qty = 1, double mark = 345.6) {
    ExternalHolding h;
    h.ticker = 2;
    h.con_id = kAaplConId;
    h.symbol = "AAPL";
    h.sec_type = "STK";
    h.exchange = "SMART";
    h.currency = "USD";
    h.multiplier = 1;
    h.quantity = qty;
    h.mark_price = mark;
    h.mark_s = kMonEarly;
    h.verified_s = kMonEarly;
    return h;
}

ExternalBaseline approved(const std::string &account, std::vector<ExternalHolding> holdings = {aapl_holding()}) {
    ExternalBaseline b;
    b.account_mask = account;
    b.account_fingerprint = account_fingerprint(account);
    b.created_s = kMonEarly;
    b.updated_s = kMonEarly;
    b.note = "operator confirmed a manual holding";
    b.holdings = std::move(holdings);
    b.checksum = "test-checksum";
    return b;
}

void put_position(BrokerSnapshot &s, std::uint64_t ticker, double qty, long con_id, double multiplier = 1,
                  const std::string &currency = "USD", const std::string &symbol = "X") {
    s.positions[ticker] = qty;
    PositionMeta meta;
    meta.con_id = con_id;
    meta.multiplier = multiplier;
    meta.currency = currency;
    meta.sec_type = "STK";
    meta.symbol = symbol;
    s.position_meta[ticker] = meta;
}

void add_aapl(BrokerSnapshot &s, double qty = 1) { put_position(s, 2, qty, kAaplConId, 1, "USD", "AAPL"); }

void test_external_holding_reconciles() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.set_external_baseline(approved("DU111"));
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    s.cash = 999655;
    add_aapl(s);
    engine.reconcile(s, kMonEarly);
    check(!engine.halted(), "an approved external holding reconciles instead of blocking");
    check(std::abs(engine.external_position(2) - 1) < 1e-9, "external quantity reported");
    check(std::abs(engine.external_notional() - 345.6) < 1e-6, "external notional = qty x mark x multiplier");
    check(std::abs(engine.position(2)) < 1e-9, "external inventory is not strategy-owned");
    check(std::abs(engine.snapshot_cash() - 999655) < 1e-6, "cash taken from the snapshot");
    check(engine.check(buy(1, 4000), 4000, true, kMonEarly).allowed,
          "trading an unrelated contract still permitted");
}

void test_external_with_unfilled_order() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.set_external_baseline(approved("DU111"));
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    add_aapl(s);
    engine.reconcile(s, kMonEarly);

    broker.on_submit = [&](const Order &o) { broker.ack(o); };
    check(engine.submit(buy(1, 4000), 4000, true, kMonEarly + 1) == ExecResult::Submitted,
          "managed order accepted alongside external inventory");

    BrokerSnapshot again = snapshot("DU111");
    add_aapl(again);
    const auto working = engine.orders().front();
    again.open_orders.push_back({working.order, OrderStatus::Submitted, 0, 0, 0});
    engine.reconcile(again, kMonEarly + 2);
    check(!engine.halted(), "reconciliation holds an external holding plus a working managed order");
    check(engine.healthy(), "one working order is still healthy");
}

void test_external_with_partial_fill() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.set_external_baseline(approved("DU111"));
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    add_aapl(s);
    engine.reconcile(s, kMonEarly);

    broker.on_submit = [&](const Order &o) {
        broker.ack(o);
        broker.partial(o, 1, 1);
        broker.fill(o, "exec-a", 1, 4000);
    };
    check(engine.submit(buy(2, 4000), 4000, true, kMonEarly + 1) == ExecResult::Submitted,
          "two-lot accepted");
    check(std::abs(engine.position(1) - 1) < 1e-9, "managed position is one contract");

    BrokerSnapshot again = snapshot("DU111");
    add_aapl(again);
    put_position(again, 1, 1, 462941472, 100, "USD", "GC");
    const auto working = engine.orders().front();
    again.open_orders.push_back({working.order, OrderStatus::PartiallyFilled, 1, 0, 0});
    engine.reconcile(again, kMonEarly + 3);
    check(!engine.halted(), "managed partial fill plus external holding reconciles");
    check(std::abs(engine.position(1) - 1) < 1e-9, "managed quantity survives reconciliation");
}

void test_restart_with_external_baseline() {
    TempDir dir;
    {
        FakeBroker broker;
        EventJournal journal(dir.journal());
        ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
        engine.set_external_baseline(approved("DU111"));
        engine.open();
        BrokerSnapshot s = snapshot("DU111");
        add_aapl(s);
        engine.reconcile(s, kMonEarly);
        broker.on_submit = [&](const Order &o) {
            broker.ack(o);
            broker.fill(o, "exec-r", o.quantity, 4000);
        };
        engine.submit(buy(1, 4000), 4000, true, kMonEarly + 1);
    }
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.set_external_baseline(approved("DU111"));
    engine.open();
    check(engine.halted(), "restart starts halted until reconciliation");

    BrokerSnapshot s = snapshot("DU111");
    add_aapl(s);
    put_position(s, 1, 1, 462941472, 100, "USD", "GC");
    engine.reconcile(s, kMonEarly + 60);
    check(!engine.halted(), "restart reconciles managed plus approved external");
    check(std::abs(engine.position(1) - 1) < 1e-9, "managed position rebuilt from the journal");
    check(std::abs(engine.external_position(2) - 1) < 1e-9, "external quantity rebuilt from the baseline");
}

void test_external_quantity_changed() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.set_external_baseline(approved("DU111"));
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    add_aapl(s);
    engine.reconcile(s, kMonEarly);

    BrokerSnapshot changed = snapshot("DU111");
    add_aapl(changed, 5); // the human bought four more shares
    bool threw = false;
    try {
        engine.reconcile(changed, kMonEarly + 60);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "an unexplained change to an external holding halts");
    check(engine.halted(), "engine halts on the changed external holding");
    check(engine.halt_reason().find("external holding changed") != std::string::npos,
          "reason names the external change: " + engine.halt_reason());
}

void test_external_holding_disappeared() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.set_external_baseline(approved("DU111"));
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    add_aapl(s);
    engine.reconcile(s, kMonEarly);

    BrokerSnapshot emptied = snapshot("DU111"); // the human sold it
    bool threw = false;
    try {
        engine.reconcile(emptied, kMonEarly + 60);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "a vanished external holding halts");
    check(engine.halted(), "halted after the external holding disappeared");
}

void test_unknown_new_position() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.set_external_baseline(approved("DU111"));
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    add_aapl(s);
    engine.reconcile(s, kMonEarly);

    BrokerSnapshot with_new = snapshot("DU111");
    add_aapl(with_new);
    put_position(with_new, 9, 10, 76792991, 1, "USD", "MSFT");
    bool threw = false;
    try {
        engine.reconcile(with_new, kMonEarly + 60);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "a new position that is in no baseline halts");
    check(engine.halt_reason().find("unexplained position") != std::string::npos,
          "reason calls it unexplained: " + engine.halt_reason());
}

void test_shared_contract_ownership() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    auto limits = limits_for("DU111");
    limits.max_position_contracts = 2;
    ExecutionEngine engine(broker, journal, limits, "DU111");
    engine.set_external_baseline(approved("DU111"));
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    add_aapl(s);
    engine.reconcile(s, kMonEarly);

    // The strategy may hold its own long in the same contract as the human's holding.
    broker.on_submit = [&](const Order &o) {
        broker.ack(o);
        broker.fill(o, "exec-s", o.quantity, 340);
    };
    Order stock = buy(1, 340);
    stock.ticker = 2;
    stock.multiplier = 1;
    check(engine.submit(stock, 340, true, kMonEarly + 1) == ExecResult::Submitted,
          "strategy may add to a contract the account already holds externally");
    check(std::abs(engine.position(2) - 1) < 1e-9, "strategy owns one share");
    check(std::abs(engine.external_position(2) - 1) < 1e-9, "the human still owns one share");

    BrokerSnapshot shared = snapshot("DU111");
    add_aapl(shared, 2); // broker net long two: one managed, one external
    engine.reconcile(shared, kMonEarly + 2);
    check(!engine.halted(), "a shared contract reconciles against managed + external");

    // Selling two would take the strategy short while the human is long and the two would
    // net to a smaller number at the broker, hiding the strategy's short.
    Order sell_two = stock;
    sell_two.side = Side::Sell;
    sell_two.quantity = 2;
    const auto verdict = engine.check(sell_two, 340, true, kMonEarly + 3);
    check(!verdict.allowed, "an order that would offset the external holding is blocked");
    check(verdict.reason.find("external holding") != std::string::npos,
          "reason names the external conflict: " + verdict.reason);

    // Reducing a strategy long back to flat is allowed: it does not cross the external side.
    broker.on_submit = [&](const Order &o) {
        broker.ack(o);
        broker.fill(o, "exec-t", o.quantity, 341);
    };
    Order sell = stock;
    sell.side = Side::Sell;
    check(engine.submit(sell, 340, true, kMonEarly + 4) == ExecResult::Submitted,
          "closing the strategy's own share is still allowed");
    check(std::abs(engine.position(2)) < 1e-9, "strategy flat again");
    check(std::abs(engine.external_position(2) - 1) < 1e-9, "external holding untouched");

    BrokerSnapshot after = snapshot("DU111");
    add_aapl(after, 1);
    engine.reconcile(after, kMonEarly + 5);
    check(!engine.halted(), "back to one external share reconciles");
}

void test_baseline_metadata_mismatch() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.set_external_baseline(approved("DU111"));
    engine.open();

    BrokerSnapshot wrong_con = snapshot("DU111");
    put_position(wrong_con, 2, 1, 999999, 1, "USD", "AAPL");
    bool threw = false;
    try {
        engine.reconcile(wrong_con, kMonEarly);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "a different con_id for the approved holding halts");
    check(engine.halt_reason().find("con_id") != std::string::npos, "reason names the con_id");

    ExecutionEngine other(broker, journal, limits_for("DU111"), "DU111");
    TempDir dir2;
    EventJournal journal2(dir2.journal());
    ExecutionEngine second(broker, journal2, limits_for("DU111"), "DU111");
    second.set_external_baseline(approved("DU111"));
    second.open();
    BrokerSnapshot wrong_mult = snapshot("DU111");
    put_position(wrong_mult, 2, 1, kAaplConId, 10, "USD", "AAPL");
    threw = false;
    try {
        second.reconcile(wrong_mult, kMonEarly);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "a multiplier that disagrees with the broker halts");
    check(second.halt_reason().find("multiplier") != std::string::npos, "reason names the multiplier");

    EventJournal journal3((TempDir{}).journal().insert(0, "")); // placeholder, unused
}

void test_baseline_binding_and_corruption() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    auto foreign = approved("DU222"); // approved for a different account
    bool threw = false;
    try {
        engine.set_external_baseline(foreign);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "a baseline for another account is refused");

    auto duplicate = approved("DU111");
    duplicate.holdings.push_back(aapl_holding());
    const auto path = dir.path / "dup.baseline";
    threw = false;
    try {
        save_baseline(path.string(), duplicate);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "a baseline with duplicate holdings cannot be written");

    auto good = approved("DU111");
    save_baseline(path.string(), good);
    auto text = [&] {
        std::ifstream in(path.string());
        std::stringstream b;
        b << in.rdbuf();
        return b.str();
    }();
    text[text.find("holding|") + 12] = '9'; // flip a digit; checksum no longer matches
    std::ofstream(path.string(), std::ios::trunc) << text;
    threw = false;
    try {
        load_baseline(path.string(), "DU111", kMonEarly, 0);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "a corrupted baseline file is refused");
}

void test_incomplete_snapshot_refused() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.set_external_baseline(approved("DU111"));
    engine.open();
    BrokerSnapshot partial = snapshot("DU111");
    partial.complete = false; // snapshot interrupted by a disconnect
    bool threw = false;
    try {
        engine.reconcile(partial, kMonEarly);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "an incomplete snapshot never enables trading");
    check(engine.halted(), "engine stays halted");
    check(!engine.check(buy(1, 4000), 4000, true, kMonEarly).allowed, "no submission while halted");
}

void test_external_contribues_to_account_exposure() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    auto limits = limits_for("DU111");
    limits.max_gross_notional = 500000;         // strategy-owned only
    limits.max_account_gross_notional = 400000; // strategy + external
    ExecutionEngine engine(broker, journal, limits, "DU111");
    auto big = aapl_holding(1000, 345.6); // 345,600 of external exposure
    engine.set_external_baseline(approved("DU111", {big}));
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    add_aapl(s, 1000);
    engine.reconcile(s, kMonEarly);
    // External exposure is widened by the mark's uncertainty (a delayed mark here), so the
    // account number is a bound, not a point estimate.
    check(engine.account_gross() >= 345600 - 1e-6, "account gross includes external holdings");
    check(engine.account_gross() <= 345600 * 1.0026, "the bound stays within the stated uncertainty (" +
                                                         std::to_string(engine.account_gross()) + ")");
    check(std::abs(engine.managed_gross()) < 1e-9, "strategy gross excludes external holdings");

    const auto verdict = engine.check(buy(1, 4000), 4000, true, kMonEarly); // 400,000 notional
    check(!verdict.allowed, "an order that fits the strategy cap but not the account cap is blocked");
    check(verdict.reason.find("account gross") != std::string::npos, "reason names the account cap: " + verdict.reason);
    check(verdict.external_notional > 345000, "preview reports the external component");

    // The same order passes on an account with no external inventory.
    TempDir dir2;
    FakeBroker broker2;
    EventJournal journal2(dir2.journal());
    ExecutionEngine clean(broker2, journal2, limits, "DU111");
    clean.open();
    clean.reconcile(snapshot("DU111"), kMonEarly);
    check(clean.check(buy(1, 4000), 4000, true, kMonEarly).allowed,
          "the identical order passes without external exposure");
}

void test_external_does_not_extend_position_cap() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    auto limits = limits_for("DU111");
    limits.max_position_contracts = 1;
    ExecutionEngine engine(broker, journal, limits, "DU111");
    engine.set_external_baseline(approved("DU111", {aapl_holding(5, 345.6)}));
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    add_aapl(s, 5);
    engine.reconcile(s, kMonEarly);

    Order stock = buy(2, 340);
    stock.ticker = 2;
    stock.multiplier = 1;
    const auto verdict = engine.check(stock, 340, true, kMonEarly);
    check(!verdict.allowed, "external size does not satisfy the strategy position cap");
    check(verdict.reason.find("position size") != std::string::npos, "reason names the position cap");
    check(std::abs(verdict.projected_position - 2) < 1e-9, "projection is strategy-owned only");
}

void test_cash_coverage_gate() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    auto limits = limits_for("DU111");
    limits.require_cash_coverage = true;
    limits.min_cash_buffer = 500;
    ExecutionEngine engine(broker, journal, limits, "DU111");
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    s.cash = 10000;
    engine.reconcile(s, kMonEarly);

    Order stock = buy(10, 100); // 1,000 notional, cash 10,000
    stock.ticker = 3;
    stock.multiplier = 1;
    check(engine.check(stock, 100, true, kMonEarly).allowed, "order inside verified cash is allowed");
    Order too_big = buy(100, 100); // 10,000 would leave no buffer
    too_big.ticker = 3;
    too_big.multiplier = 1;
    const auto verdict = engine.check(too_big, 100, true, kMonEarly);
    check(!verdict.allowed, "an order that would breach the cash buffer is blocked");
    check(verdict.reason.find("cash") != std::string::npos, "reason names cash");

    // Without a snapshot cash figure the gate must fail closed, not assume infinite cash.
    TempDir dir2;
    FakeBroker broker2;
    EventJournal journal2(dir2.journal());
    ExecutionEngine unverified(broker2, journal2, limits, "DU111");
    unverified.open();
    check(!unverified.check(stock, 100, true, kMonEarly).allowed,
          "no cash knowledge blocks a cash-covered order");
}

void test_baseline_is_journaled() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.set_external_baseline(approved("DU111"));
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    add_aapl(s);
    engine.reconcile(s, kMonEarly);

    std::ifstream in(dir.journal());
    std::stringstream buffer;
    buffer << in.rdbuf();
    const auto text = buffer.str();
    check(text.find("exec_baseline") != std::string::npos, "the reconciliation journals the baseline it used");
}

// ------------------------------------------------- price sources and uncertainty

void test_price_source_policy() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    engine.reconcile(snapshot("DU111"), kMonEarly);
    const Order o = buy(1, 4000);

    check(engine.check(o, PriceMark{4000, PriceSource::Live, kMonEarly}, kMonEarly).allowed,
          "a live quote prices an order");
    check(engine.check(o, PriceMark{4000, PriceSource::Delayed, kMonEarly}, kMonEarly).allowed,
          "a fresh delayed quote prices an order");

    const auto close = engine.check(o, PriceMark{4000, PriceSource::Close, kMonEarly - 3600}, kMonEarly);
    check(!close.allowed, "a daily close cannot price a new order");
    check(close.reason.find("not a current quote") != std::string::npos, "reason: " + close.reason);

    const auto manual = engine.check(o, PriceMark{4000, PriceSource::Operator, kMonEarly}, kMonEarly);
    check(!manual.allowed, "an operator mark cannot price a new order");

    const auto missing = engine.check(o, PriceMark{0, PriceSource::Missing, 0}, kMonEarly);
    check(!missing.allowed, "no price blocks the order");
    check(missing.reason.find("no usable market price") != std::string::npos, "reason: " + missing.reason);

    const auto stale = engine.check(o, PriceMark{4000, PriceSource::Delayed, kMonEarly - 4000}, kMonEarly);
    check(!stale.allowed, "a delayed quote past the policy age is refused");
    check(stale.reason.find("old") != std::string::npos, "reason names the age: " + stale.reason);

    const auto live_stale = engine.check(o, PriceMark{4000, PriceSource::Live, kMonEarly - 120}, kMonEarly);
    check(!live_stale.allowed, "a live quote older than the live limit is refused");

    auto relaxed = limits_for("DU111");
    relaxed.price_policy.allow_non_live_order_price = true;
    ExecutionEngine lenient(broker, journal, relaxed, "DU111");
    lenient.set_clock([&] { return kMonEarly; });
    lenient.open();
    lenient.reconcile(snapshot("DU111"), kMonEarly);
    check(lenient.check(o, PriceMark{4000, PriceSource::Close, kMonEarly - 3600}, kMonEarly).allowed,
          "the switch is explicit: with it on, a close may price an order");
}

void test_external_mark_staleness_blocks() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    auto stale = aapl_holding(1, 345.6);
    stale.mark_source = "close";
    stale.mark_s = kMonEarly - 30 * 86400; // a month-old close
    engine.set_external_baseline(approved("DU111", {stale}));
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    add_aapl(s);
    bool threw = false;
    try {
        engine.reconcile(s, kMonEarly);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "a month-old daily close cannot act as a mark");
    check(engine.halted(), "engine halts on the unusable external mark");

    // A week-old close is inside the policy and reconciles, but it widens the exposure bound.
    TempDir dir2;
    FakeBroker broker2;
    EventJournal journal2(dir2.journal());
    ExecutionEngine fresh(broker2, journal2, limits_for("DU111"), "DU111");
    auto recent = aapl_holding(1, 345.6);
    recent.mark_source = "close";
    recent.mark_s = kMonEarly - 2 * 86400;
    fresh.set_external_baseline(approved("DU111", {recent}));
    fresh.open();
    BrokerSnapshot s2 = snapshot("DU111");
    add_aapl(s2);
    fresh.reconcile(s2, kMonEarly);
    check(!fresh.halted(), "a two-day-old close is usable as a mark");
    check(fresh.external_notional_bound() > fresh.external_notional(),
          "a close widens the exposure bound beyond its point value");
}

void test_fill_after_cancel_request() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    engine.reconcile(snapshot("DU111"), kMonEarly);
    broker.on_submit = [&](const Order &o) { broker.ack(o); };
    check(engine.submit(buy(1, 4000), 4000, true, kMonEarly + 1) == ExecResult::Submitted, "accepted");

    engine.cancel("paper-1", kMonEarly + 2);
    check(engine.find("paper-1")->status == ExecStatus::CancelPending, "cancel pending, not cancelled");

    // The fill lands after the cancel request: the order filled, the request did not win.
    broker.fill(engine.find("paper-1")->order, "exec-cancel-race", 1, 4000);
    check(engine.find("paper-1")->status == ExecStatus::Filled,
          "a fill after a cancel request is recorded as a fill");
    check(std::abs(engine.position(1) - 1) < 1e-9, "the position is booked");
    check(engine.find("paper-1")->filled == 1, "filled quantity recorded once");
}

void test_disconnect_during_cancel() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    engine.reconcile(snapshot("DU111"), kMonEarly);
    broker.on_submit = [&](const Order &o) { broker.ack(o); };
    engine.submit(buy(1, 4000), 4000, true, kMonEarly + 1);

    broker.throw_on_cancel = true;
    engine.cancel("paper-1", kMonEarly + 2);
    check(engine.find("paper-1")->status == ExecStatus::Quarantined,
          "a cancel that raises leaves the order quarantined, not cancelled");
    check(engine.halted(), "the engine halts instead of guessing");
    check(engine.halt_reason().find("cancel outcome unknown") != std::string::npos,
          "reason names the unknown cancel: " + engine.halt_reason());
    check(!engine.check(buy(1, 4000), 4000, true, kMonEarly + 3).allowed,
          "no new submissions while the cancel outcome is unknown");
}

void test_kill_switch_mid_lifecycle() {
    TempDir dir;
    {
        FakeBroker broker;
        EventJournal journal(dir.journal());
        ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
        engine.open();
        engine.reconcile(snapshot("DU111"), kMonEarly);
        broker.on_submit = [&](const Order &o) { broker.ack(o); };
        engine.submit(buy(1, 4000), 4000, true, kMonEarly + 1);

        engine.kill("operator halt");
        check(engine.halted(), "kill switch halts");
        check(engine.find("paper-1")->status == ExecStatus::Acknowledged,
              "the working order keeps its real state; it is not cancelled or forgotten");
        check(!engine.check(buy(1, 4000), 4000, true, kMonEarly + 2).allowed, "new orders blocked");
    } // release the journal lock before simulating the restart

    // Restart: the halt is durable, and the working order is quarantined until reconciled.
    FakeBroker broker2;
    EventJournal journal2(dir.journal());
    ExecutionEngine restarted(broker2, journal2, limits_for("DU111"), "DU111");
    restarted.open();
    check(restarted.halted(), "the kill switch survives a restart");
    check(restarted.halt_reason().find("operator halt") != std::string::npos,
          "the persisted reason is restored: " + restarted.halt_reason());
}


// ---------------------------------------------------------------- partial fills

void test_partial_fill_before_acknowledgement() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    std::int64_t clock = kMonEarly;
    engine.set_clock([&] { return clock; });
    engine.open();
    engine.reconcile(snapshot("DU111"), clock);

    // The execution report overtakes the order status: the order is demonstrably working.
    broker.on_submit = [&](const Order &o) { broker.fill(o, "pre-ack", 1, 4000.0); };
    check(engine.submit(buy(2, 4000), 4000, true, clock) == ExecResult::Submitted, "2-lot accepted");
    auto o = *engine.find("paper-1");
    check(o.status == ExecStatus::PartiallyFilled, "a fill before any status leaves it partially filled");
    check(o.filled == 1.0, "the executed contract is booked");

    engine.tick(clock + 3600);
    check(engine.find("paper-1")->status == ExecStatus::PartiallyFilled,
          "the acknowledgement budget cannot fire once an execution proves the order is working");
    check(!engine.halted(), "an identified partial fill does not halt the engine");
}

void test_partial_fill_then_cancel_waits_for_terminal() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    auto limits = limits_for("DU111");
    limits.max_outstanding_orders = 1;
    ExecutionEngine engine(broker, journal, limits, "DU111");
    std::int64_t clock = kMonEarly;
    engine.set_clock([&] { return clock; });
    engine.open();
    engine.reconcile(snapshot("DU111"), clock);

    broker.on_submit = [&](const Order &o) { broker.ack(o); };
    engine.submit(buy(3, 4000), 4000, true, clock);
    const auto order = engine.find("paper-1")->order;
    broker.fill(order, "pf-1", 1, 4000.0);
    check(engine.find("paper-1")->status == ExecStatus::PartiallyFilled, "one of three filled");
    check(engine.check(buy(1, 4000), 4000, true, clock + 1).reason == "maximum outstanding orders reached",
          "a working partial fill still occupies the only slot");

    engine.cancel("paper-1", clock + 5);
    check(engine.find("paper-1")->status == ExecStatus::CancelPending, "cancel pending after the partial");
    check(engine.find("paper-1")->filled == 1.0, "the fill survives the cancel request");

    // Only the broker's own terminal status ends the wait; it is what makes the remaining
    // two contracts dead.
    broker.status_with_fill(order, OrderStatus::Cancelled, 1);
    auto o = *engine.find("paper-1");
    check(o.status == ExecStatus::Cancelled, "broker confirmation closes the order");
    check(is_terminal(o.status), "cancelled is terminal even with a partial fill");
    check(std::abs(engine.position(1) - 1.0) < 1e-9, "only the filled contract is held");
    check(engine.check(buy(1, 4000), 4000, true, clock + 6).allowed,
          "a settled order releases the outstanding-order slot");
}

void test_late_fill_after_cancellation_keeps_terminal_state() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    std::int64_t clock = kMonEarly;
    engine.set_clock([&] { return clock; });
    engine.open();
    engine.reconcile(snapshot("DU111"), clock);

    broker.on_submit = [&](const Order &o) { broker.ack(o); };
    engine.submit(buy(3, 4000), 4000, true, clock);
    const auto order = engine.find("paper-1")->order;
    broker.fill(order, "pre-cancel", 1, 4000.0);
    engine.cancel("paper-1", clock + 5);
    broker.status_with_fill(order, OrderStatus::Cancelled, 1);
    check(engine.find("paper-1")->status == ExecStatus::Cancelled, "cancelled with one contract filled");

    // An execution report for a fill that raced the cancel arrives afterwards.
    broker.fill(order, "late-1", 1, 4000.0);
    auto o = *engine.find("paper-1");
    check(o.filled == 2.0, "the late execution is still booked");
    check(o.status == ExecStatus::Cancelled, "a settled order is not reopened by a late fill");
    check(is_terminal(o.status), "it stays terminal, so it cannot hold an order slot forever");

    // If the remainder really did fill, completion still wins.
    broker.fill(order, "late-2", 1, 4000.0);
    check(engine.find("paper-1")->status == ExecStatus::Filled, "a fully filled order is Filled");
    check(std::abs(engine.position(1) - 3.0) < 1e-9, "all three contracts booked");
}

void test_cancel_timeout_measured_from_request() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    auto limits = limits_for("DU111");
    limits.cancel_timeout_s = 30;
    ExecutionEngine engine(broker, journal, limits, "DU111");
    std::int64_t clock = kMonEarly;
    engine.set_clock([&] { return clock; });
    engine.open();
    engine.reconcile(snapshot("DU111"), clock);

    broker.on_submit = [&](const Order &o) { broker.ack(o); };
    engine.submit(buy(2, 4000), 4000, true, clock);
    const auto order = engine.find("paper-1")->order;
    engine.cancel("paper-1", clock + 2); // the budget runs from here

    // A fill arrives 20 s into the cancel and moves the order's updated timestamp.
    clock = kMonEarly + 22;
    broker.fill(order, "during-cancel", 1, 4000.0);
    auto o = *engine.find("paper-1");
    check(o.status == ExecStatus::CancelPending, "a partial fill during the cancel keeps the cancel pending");
    check(o.filled == 1.0, "the partial fill is booked");
    check(o.updated_s == clock && o.cancel_requested_s == kMonEarly + 2,
          "the fill moved updated_s but not the cancel request instant");
    engine.tick(kMonEarly + 22);
    check(engine.find("paper-1")->status == ExecStatus::CancelPending, "20 s in, the budget has not expired");

    engine.tick(kMonEarly + 33);
    auto after = *engine.find("paper-1");
    check(after.status == ExecStatus::Quarantined,
          "31 s after the request the cancel is unconfirmed, whatever the fill did to the timestamps");
    check(after.note == "cancel not confirmed within 30s", "note names the expired budget: " + after.note);
    check(engine.halted(), "engine halts on an unconfirmed cancel");
}

void test_unconfirmed_cancel_after_partial_fill() {
    TempDir dir;
    const auto account = std::string("DU111");
    {
        FakeBroker broker;
        EventJournal journal(dir.journal());
        auto limits = limits_for(account);
        limits.cancel_timeout_s = 30;
        ExecutionEngine engine(broker, journal, limits, account);
        std::int64_t clock = kMonEarly;
        engine.set_clock([&] { return clock; });
        engine.open();
        engine.reconcile(snapshot(account), clock);

        broker.on_submit = [&](const Order &o) { broker.ack(o); };
        engine.submit(buy(2, 4000), 4000, true, clock);
        broker.fill(engine.find("paper-1")->order, "unc-1", 1, 4000.0);
        engine.cancel("paper-1", clock + 2);
        engine.tick(clock + 40);

        auto o = *engine.find("paper-1");
        check(o.status == ExecStatus::Quarantined, "unconfirmed cancel quarantines the order");
        check(engine.halted(), "and halts the engine");
        check(!engine.check(buy(1, 4000), 4000, true, clock + 41).allowed, "no new orders after the halt");
    }
    const auto text = [&] {
        std::ifstream in(dir.journal());
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }();
    check(text.find("exec_quarantine") != std::string::npos, "journal carries exec_quarantine");
    check(text.find("exec_kill") != std::string::npos, "journal carries exec_kill with the reason");
    check(text.find("unconfirmed cancel for paper-1") != std::string::npos, "kill reason names the order");

    // Restart: the partial fill survives, the order stays unresolved, nothing is resent.
    FakeBroker broker2;
    EventJournal journal2(dir.journal());
    ExecutionEngine restarted(broker2, journal2, limits_for(account), account);
    std::int64_t clock = kMonEarly + 60;
    restarted.set_clock([&] { return clock; });
    restarted.open();
    check(restarted.find("paper-1")->status == ExecStatus::Quarantined, "quarantine survives the restart");
    check(restarted.halted(), "the restart stays halted until reconciliation");
    check(std::abs(restarted.position(1) - 1.0) < 1e-9, "the partial fill is remembered");
    Order again = buy(2, 4000);
    again.client_key = "paper-1";
    check(restarted.submit(again, 4000, true, clock) == ExecResult::Duplicate,
          "a restart cannot resubmit the order");
    check(broker2.submitted.empty(), "the restarted engine sent nothing");
}

void test_replay_rebuilds_partial_fill_commissions() {
    TempDir dir;
    const auto account = std::string("DU111");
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
            broker.fill(o, "pc-1", 1, 4000.0);
            broker.cb.on_commission({"pc-1", 2.5, "USD"});
        };
        engine.submit(buy(2, 4000), 4000, true, clock);
        check(std::abs(engine.find("paper-1")->commission - 2.5) < 1e-9, "commission attached to the order");
    }
    FakeBroker broker2;
    EventJournal journal2(dir.journal());
    ExecutionEngine restarted(broker2, journal2, limits_for(account), account);
    std::int64_t clock = kMonEarly + 60;
    restarted.set_clock([&] { return clock; });
    restarted.open();
    check(std::abs(restarted.find("paper-1")->commission - 2.5) < 1e-9,
          "per-order commission is rebuilt from the execution records on replay: " +
              std::to_string(restarted.find("paper-1")->commission));
    check(std::abs(restarted.realized_today(clock) + 2.5) < 1e-9,
          "and the day's fee total is rebuilt too: " + std::to_string(restarted.realized_today(clock)));
    check(std::abs(restarted.position(1) - 1.0) < 1e-9, "half-filled order remembered");
    check(restarted.find("paper-1")->status == ExecStatus::Quarantined, "still working, so quarantined");
}

// ---------------------------------------------------------------- trading day

void test_trading_day_is_the_cme_trade_date() {
    // 2026-11-30 12:38 ET: the instant the smoke preview reported as "2026-11-29".
    check(trading_day_key(1796060280) == "2026-11-30",
          "12:38 ET Monday is trade date Monday, not the Sunday its session opened on: " +
              trading_day_key(1796060280));
    check(trading_day_key(1796079599) == "2026-11-30", "17:59:59 ET is still Monday's trade date");
    check(trading_day_key(1796079600) == "2026-12-01", "18:00:00 ET opens trade date Tuesday");
    check(trading_day_key(1795993200) == "2026-11-30", "Sunday 18:00 ET is already Monday's trade date");
    check(trading_day_key(1795820340) == "2026-11-27", "Friday 17:59 ET stays Friday's trade date");
    // Daylight saving: the boundary is 18:00 local, i.e. 22:00 UTC in July.
    check(trading_day_key(1784152799) == "2026-07-15", "18:00 EDT boundary, still Wednesday");
    check(trading_day_key(1784152800) == "2026-07-16", "18:00 EDT rolls to Thursday");
    check(trading_day_key(1784131200) == "2026-07-15", "12:00 EDT is the same trade date");
}

void test_daily_loss_resets_exactly_at_the_session_boundary() {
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

    broker.on_submit = [&](const Order &o) { broker.ack(o); broker.fill(o, "b-open", 1, 4000.0); };
    engine.submit(buy(1, 4000), 4000, true, clock);
    broker.on_submit = [&](const Order &o) { broker.ack(o); broker.fill(o, "b-close", 1, 3990.0); };
    Order sell = buy(1, 3990);
    sell.side = Side::Sell;
    engine.submit(sell, 3990, true, clock);
    check(engine.realized_today(clock) < -500, "loss over the cap on Monday's trade date");

    check(!engine.check(buy(1, 4000), 4000, true, 1796079599).allowed,
          "11 seconds before 18:00 ET the loss still counts");
    check(engine.check(buy(1, 4000), 4000, true, 1796079600).allowed,
          "the 18:00 ET instant resets the counter to the new trade date");
    check(engine.realized_today(1796079600) == 0, "no realised loss on the new trade date");
}

// ---------------------------------------------------------------- alert evidence

void test_alert_evidence_file() {
    TempDir dir;
    const auto first = append_alert(dir.journal(), 1796060280, "DU111", "paper-1", "quarantined", 0.5,
                                "unacknowledged order paper-1; not resent, reconcile manually");
    std::ifstream in(first);
    std::string line;
    std::getline(in, line);
    check(line == "ALERT 1796060280 account=DU111 key=paper-1 status=quarantined filled=0.5 "
                   "halt='unacknowledged order paper-1; not resent, reconcile manually'",
          "alert line: " + line);
    append_alert(dir.journal(), 1796060290, "DU111", "paper-1", "cancel_pending", 0, "cancel not confirmed");
    std::ifstream again(first);
    int lines = 0;
    std::string text;
    while (std::getline(again, line)) {
        ++lines;
        text += line + "\n";
    }
    check(lines == 2, "alerts append, they do not overwrite the previous evidence");
    check(text.find("status=cancel_pending") != std::string::npos, "the second alert is present");
    check(append_alert(dir.journal(), 1, "DU111", "k", "quarantined", 0, "a|b\nc").find(".alert") != std::string::npos,
          "separators are cleaned out of free text");
    std::ifstream tail_stream(first);
    std::string last;
    while (std::getline(tail_stream, line))
        last = line;
    check(last.find("halt='a/b/c'") != std::string::npos, "free text cannot smuggle a separator: " + last);
}

// ---------------------------------------------------------------- execution recovery
//
// A fill that lands while the process is down is invisible without asking the broker for
// its executions: the order is gone from open orders, so no adoption happens, and a
// position mismatch alone cannot say which order filled, at what price, or in what size.

Fill recovered_fill(const std::string &exec_id, const std::string &key, OrderId broker_id,
                    double qty, double price, Side side = Side::Buy, std::uint64_t ticker = 1) {
    Fill f;
    f.execution_id = exec_id;
    f.client_key = key;
    f.order_id = broker_id;
    f.ticker = ticker;
    f.side = side;
    f.quantity = qty;
    f.price = price;
    f.executed_at = "2026-12-01T14:30:00Z";
    return f;
}

// Leaves a journal with one acknowledged, working order and no fill.
void leave_working_order(const TempDir &dir, double qty = 1) {
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    engine.reconcile(snapshot("DU111"), kMonEvening);
    broker.on_submit = [&](const Order &o) { broker.ack(o); };
    engine.submit(buy(qty, 4000), 4000, true, kMonEvening + 1);
}

std::size_t count_records(const TempDir &dir, const std::string &type) {
    std::ifstream in(dir.journal());
    std::string line;
    std::size_t n = 0;
    while (std::getline(in, line))
        if (line.find("\"" + type + "\"") != std::string::npos)
            ++n;
    return n;
}

void test_recovered_fill_after_outage() {
    TempDir dir;
    leave_working_order(dir);

    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open(); // the working order is quarantined: the process cannot know it filled
    check(!engine.healthy(), "an unreconciled working order blocks the session");

    BrokerSnapshot s = snapshot("DU111");
    s.positions[1] = 1.0;
    s.executions.push_back(recovered_fill("exec-r1", "paper-1", 77, 1, 4000));
    engine.reconcile(s, kMonEvening + 60);

    const auto o = *engine.find("paper-1");
    check(o.status == ExecStatus::Filled, "a recovered execution resolves the order");
    check(std::abs(o.filled - 1) < 1e-9, "recovered quantity is booked");
    check(std::abs(o.avg_price - 4000) < 1e-9, "recovered price is booked");
    check(std::abs(engine.position(1) - 1.0) < 1e-9, "book position matches the broker");
    check(engine.healthy(), "journal, executions and position agree");
}

void test_recovered_execution_is_idempotent() {
    TempDir dir;
    leave_working_order(dir);

    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    s.positions[1] = 1.0;
    s.executions.push_back(recovered_fill("exec-r1", "paper-1", 77, 1, 4000));
    s.executions.push_back(recovered_fill("exec-r1", "paper-1", 77, 1, 4000)); // broker repeats it
    engine.reconcile(s, kMonEvening + 60);
    check(std::abs(engine.find("paper-1")->filled - 1) < 1e-9, "a repeated execution id books once");
    check(count_records(dir, "exec_fill") == 1, "exactly one exec_fill record");

    // A later reconnect re-requests the same history; nothing is double counted.
    engine.reconcile(s, kMonEvening + 120);
    check(std::abs(engine.find("paper-1")->filled - 1) < 1e-9, "re-request of the same history is a no-op");
    check(count_records(dir, "exec_fill") == 1, "still exactly one exec_fill record");
    check(engine.healthy(), "engine healthy after a repeated history");
}

void test_recovered_execution_for_unknown_order() {
    TempDir dir;
    leave_working_order(dir);

    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    s.positions[1] = 1.0;
    s.executions.push_back(recovered_fill("exec-ghost", "somebody-else", 91, 1, 4000));
    bool threw = false;
    try {
        engine.reconcile(s, kMonEvening + 60);
    } catch (const std::exception &) { threw = true; }
    check(threw, "an execution belonging to no journaled order halts reconciliation");
    check(engine.halted(), "halted rather than trading on an unexplained execution");
    check(engine.halt_reason().find("exec-ghost") != std::string::npos,
          "halt reason names the execution (" + engine.halt_reason() + ")");
}

void test_recovered_partial_fill_stays_quarantined() {
    TempDir dir;
    leave_working_order(dir, 3);

    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    s.positions[1] = 1.0;                   // filled 1 of 3 while down
    s.executions.push_back(recovered_fill("exec-p1", "paper-1", 77, 1, 4000));
    engine.reconcile(s, kMonEvening + 60);

    const auto o = *engine.find("paper-1");
    check(std::abs(o.filled - 1) < 1e-9, "the partial fill is booked");
    check(o.status == ExecStatus::Quarantined,
          "an order partly filled and no longer working cannot be completed automatically");
    check(!engine.healthy(), "quarantine blocks the session until a human resolves it");
}

void test_recovered_fill_larger_than_order_halts() {
    TempDir dir;
    leave_working_order(dir, 1);

    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    s.positions[1] = 2.0;
    s.executions.push_back(recovered_fill("exec-big", "paper-1", 77, 2, 4000));
    engine.reconcile(s, kMonEvening + 60);
    check(std::abs(engine.position(1) - 2.0) < 1e-9, "the full broker-reported execution is booked");
    check(engine.reconciliation_required(), "the overfill is flagged for reconciliation");
    check(engine.halted(), "automated orders stop until it is reconciled");
    bool threw = false;
    try {
        engine.resume();
    } catch (const std::exception &) { threw = true; }
    check(threw, "resume refuses while the unexpected execution is unacknowledged");
    engine.acknowledge_reconciliation("operator checked TWS", kMonEvening + 120);
    engine.resume();
    check(!engine.halted() && !engine.reconciliation_required(), "explicit acknowledgement and resume clear it");
}

void test_missing_execution_history_halts() {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    BrokerSnapshot s = snapshot("DU111");
    s.executions_complete = false; // adapter never saw execDetailsEnd
    bool threw = false;
    try {
        engine.reconcile(s, kMonEvening);
    } catch (const std::exception &) { threw = true; }
    check(threw, "a snapshot with no completed execution history is refused");
    check(engine.halted(), "halted: an empty list is not evidence that nothing filled");
}

void test_late_commission_for_recovered_fill() {
    TempDir dir;
    leave_working_order(dir);

    FakeBroker broker;
    EventJournal journal(dir.journal());
    ExecutionEngine engine(broker, journal, limits_for("DU111"), "DU111");
    engine.open();
    // The commission can be reported before the execution it belongs to is booked: it must
    // stay pending (and must not throw) rather than being guessed onto another order.
    broker.cb.on_commission({"exec-r1", 4.25, "USD"});
    BrokerSnapshot s = snapshot("DU111");
    s.positions[1] = 1.0;
    s.executions.push_back(recovered_fill("exec-r1", "paper-1", 77, 1, 4000));
    engine.reconcile(s, kMonEvening + 60);
    check(std::abs(engine.find("paper-1")->commission - 4.25) < 1e-9,
          "late commission is attributed to the recovered execution");
    broker.cb.on_commission({"exec-r1", 3.00, "USD"}); // broker correction, not a second charge
    check(std::abs(engine.find("paper-1")->commission - 3.00) < 1e-9,
          "a corrected commission replaces rather than adds");
}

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
    run("external_reconcile", test_external_holding_reconciles);
    run("external_open_order", test_external_with_unfilled_order);
    run("external_partial", test_external_with_partial_fill);
    run("external_restart", test_restart_with_external_baseline);
    run("external_changed", test_external_quantity_changed);
    run("external_vanished", test_external_holding_disappeared);
    run("unknown_new_position", test_unknown_new_position);
    run("shared_contract", test_shared_contract_ownership);
    run("baseline_metadata", test_baseline_metadata_mismatch);
    run("baseline_corrupt", test_baseline_binding_and_corruption);
    run("incomplete_snapshot", test_incomplete_snapshot_refused);
    run("account_exposure", test_external_contribues_to_account_exposure);
    run("position_cap", test_external_does_not_extend_position_cap);
    run("cash_coverage", test_cash_coverage_gate);
    run("recovered_fill", test_recovered_fill_after_outage);
    run("recovered_idempotent", test_recovered_execution_is_idempotent);
    run("recovered_unknown_order", test_recovered_execution_for_unknown_order);
    run("recovered_partial", test_recovered_partial_fill_stays_quarantined);
    run("recovered_overfill", test_recovered_fill_larger_than_order_halts);
    run("missing_exec_history", test_missing_execution_history_halts);
    run("late_commission", test_late_commission_for_recovered_fill);
    run("baseline_journaled", test_baseline_is_journaled);
    run("price_sources", test_price_source_policy);
    run("external_mark_age", test_external_mark_staleness_blocks);
    run("fill_after_cancel", test_fill_after_cancel_request);
    run("disconnect_cancel", test_disconnect_during_cancel);
    run("kill_mid_lifecycle", test_kill_switch_mid_lifecycle);

    run("partial_fill_before_ack", test_partial_fill_before_acknowledgement);
    run("partial_fill_then_cancel", test_partial_fill_then_cancel_waits_for_terminal);
    run("late_fill_after_cancel", test_late_fill_after_cancellation_keeps_terminal_state);
    run("cancel_timeout_from_request", test_cancel_timeout_measured_from_request);
    run("unconfirmed_cancel_partial", test_unconfirmed_cancel_after_partial_fill);
    run("replay_partial_commissions", test_replay_rebuilds_partial_fill_commissions);
    run("trade_date_boundary", test_trading_day_is_the_cme_trade_date);
    run("daily_loss_boundary", test_daily_loss_resets_exactly_at_the_session_boundary);
    run("alert_evidence", test_alert_evidence_file);
    if (failures) {
        std::cerr << failures << " execution check(s) failed (" << checks << " run)\n";
        return 1;
    }
    std::cout << "Paper execution: lifecycle, idempotency, timeouts, recovery, risk and "
                 "account isolation passed ("
              << checks << " checks)\n";
    return 0;
}
