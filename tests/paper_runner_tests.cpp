// Receipt-time runner tests: entry gating on a live quote, protective exits, timed flatten,
// position safety on exits, disconnects, restarts and the kill switch. Fake broker only.
#include "PaperRunner.hpp"
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <unistd.h>

using namespace algo;
using namespace algo::paper;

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
        static int n = 0;
        path = std::filesystem::temp_directory_path() / ("runner-test-" + std::to_string(::getpid()) + "-" + std::to_string(n++));
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    std::string journal() const { return (path / "orders.journal").string(); }
    std::string audit() const { return (path / "audit.jsonl").string(); }
    std::string kill() const { return (path / "KILL").string(); }
};

struct FakeBroker : Broker {
    bool connected{true};
    BrokerCallbacks cb;
    int submits{0}, cancels{0};
    std::vector<Order> submitted;
    std::function<void(const Order &)> on_submit;
    void connect() override { connected = true; }
    void disconnect() override { connected = false; }
    bool ready() const override { return connected; }
    void submit(const Order &o) override {
        ++submits;
        submitted.push_back(o);
        if (on_submit)
            on_submit(o);
    }
    void cancel(OrderId) override { ++cancels; }
    void request_snapshot() override {}
    void poll() override {}
    void set_callbacks(BrokerCallbacks c) override { cb = std::move(c); }
    void ack(const Order &o) { cb.on_order({o.id, OrderStatus::Submitted, 0, o.quantity, ""}); }
    void fill(const Order &o, const std::string &exec_id, double qty, double price) {
        Fill f;
        f.execution_id = exec_id;
        f.order_id = o.id;
        f.ticker = o.ticker;
        f.side = o.side;
        f.quantity = qty;
        f.price = price;
        f.client_key = o.client_key;
        cb.on_fill(f);
    }
    // Cumulative filled must be reported honestly: the engine treats a fill going backwards as
    // an invalid update and halts.
    void status(const Order &o, OrderStatus s, double filled = 0, const std::string &why = {}) {
        cb.on_order({o.id, s, filled, o.quantity - filled, why});
    }
};

constexpr std::int64_t kNow = 1797000000; // 2026-12-11 14:40 UTC

BrokerSnapshot snap(const std::string &account, double pos = 0) {
    BrokerSnapshot s;
    s.account = account;
    s.currency = "USD";
    s.executions_complete = true;
    s.complete = true;
    if (pos != 0)
        s.positions[1] = pos;
    return s;
}

TrialConfig configured(const TempDir &d, int qty = 1) {
    TrialConfig c;
    c.armed = true;
    c.con_id = 840227399;
    c.quantity = qty;
    c.max_position_contracts = qty;
    c.max_order_notional = 60000.0 * qty;
    c.max_daily_loss = 300;
    c.stale_cutoff_s = 120;
    c.window_start_utc = "13:30";
    c.window_end_utc = "19:00";
    c.allowed_accounts = {"DUR336102"};
    c.kill_file = d.kill();
    return c;
}

ExecLimits exec_limits() {
    ExecLimits l;
    l.allowed_accounts = {"DUR336102"};
    l.max_order_notional = 60000;
    l.max_position_contracts = 2;
    l.max_daily_realized_loss = 300;
    l.max_outstanding_orders = 2;
    l.ack_timeout_s = 30;
    l.cancel_timeout_s = 30;
    return l;
}

Signal long_signal(std::int64_t decision = kNow) {
    Signal s;
    s.arm = "orb";
    s.session = "2026-12-28";
    s.side = Side::Buy;
    s.decision_utc = decision;
    s.level = 28381.5;
    return s;
}

Quote live(double bid, double ask, std::int64_t at = kNow) {
    Quote q;
    q.bid = bid;
    q.ask = ask;
    q.last = bid;
    q.source = PriceSource::Live;
    q.received_utc = at;
    return q;
}

struct Fixture {
    TempDir dir;
    FakeBroker broker;
    std::unique_ptr<EventJournal> journal;
    TrialConfig cfg;
    ExecLimits limits;
    std::unique_ptr<PaperTrader> trader;
    std::unique_ptr<Runner> runner;
    double pos{};

    explicit Fixture(int qty = 1, bool new_journal = true) {
        cfg = configured(dir, qty);
        limits = exec_limits();
        limits.max_position_contracts = qty;
        limits.max_order_notional = 60000.0 * qty;
        make(new_journal);
    }
    void make(bool new_journal) {
        journal = std::make_unique<EventJournal>(dir.journal());
        trader = std::make_unique<PaperTrader>(broker, *journal, limits, cfg, "DUR336102", dir.audit());
        trader->open();
        trader->set_managed_account_verified(true);
        trader->engine().reconcile(snap("DUR336102", pos), kNow);
        runner = std::make_unique<Runner>(*trader, cfg, RunnerRules{}, "2026-12-28", kNow + 7200, kNow + 8000,
                                          dir.audit());
    }
    // Send an entry and fill it at `px`.
    const Order &open(double px = 28381.0) {
        if (!runner->on_signal(long_signal(), live(px - 0.25, px), kNow)) {
            std::cerr << "fixture could not open a position: " << runner->note() << '\n';
            static Order none;
            return none;
        }
        const Order &o = broker.submitted.back();
        broker.ack(o);
        broker.fill(o, "entry-fill", o.quantity, px);
        runner->tick(kNow + 1, std::nullopt);
        return o;
    }
};

// ---------- entry ----------------------------------------------------------------------

void test_entry_is_a_limit_at_the_touch() {
    Fixture f;
    const bool sent = f.runner->on_signal(long_signal(), live(28380.75, 28381.0), kNow);
    check(sent, "entry sent on a live quote inside the cap");
    check(f.broker.submits == 1, "one order reached the broker");
    const Order &o = f.broker.submitted.back();
    check(o.type == OrderType::Limit, "entry is a limit, never a market order");
    check(std::abs(*o.limit_price - 28381.0) < 1e-9, "limit is at the ask");
    check(std::abs(o.quantity - 1) < 1e-9, "configured quantity");
    check(o.client_key.ends_with(":entry"), "entry carries its own client key");
    check(f.runner->phase() == Runner::Phase::Entering, "phase is Entering");
}

void test_entry_gates() {
    Fixture f;
    Quote delayed = live(28380.75, 28381.0);
    delayed.source = PriceSource::Delayed;
    check(!f.runner->on_signal(long_signal(), delayed, kNow), "a delayed quote is not a timely quote");
    check(!f.runner->on_signal(long_signal(), live(28380.75, 28381.0, kNow - 500), kNow), "a stale quote is refused");
    check(!f.runner->on_signal(long_signal(), live(28379.75, 28380.5), kNow), "a 3-tick spread is refused");
    check(!f.runner->on_signal(long_signal(), live(28400.0, 28400.25), kNow), "a quote 18.75 above the level is refused");
    Quote one_sided = live(28380.75, 28381.0);
    one_sided.ask = 0;
    check(!f.runner->on_signal(long_signal(), one_sided, kNow), "a one-sided quote is refused");
    check(f.broker.submits == 0, "no order on any refused entry");
    check(f.runner->phase() == Runner::Phase::Flat, "still flat");
}

void test_kill_switch_blocks_entry() {
    Fixture f;
    engage_kill_switch(f.dir.kill(), "operator");
    check(!f.runner->on_signal(long_signal(), live(28380.75, 28381.0), kNow), "kill switch blocks the entry");
    check(f.broker.submits == 0, "nothing sent");
}

// ---------- fills, timeouts, rejections ------------------------------------------------

void test_partial_fill_then_entry_timeout() {
    Fixture f(2);
    check(f.runner->on_signal(long_signal(), live(28381.0, 28381.25), kNow), "entry sent");
    const Order &o = f.broker.submitted.back();
    f.broker.ack(o);
    f.broker.fill(o, "p1", 1, 28381.25); // half filled
    f.runner->tick(kNow + 10, std::nullopt);
    check(f.runner->phase() == Runner::Phase::Entering, "still waiting while the entry is working");
    check(std::abs(f.trader->position() - 1) < 1e-9, "the partial fill is a real position");
    f.runner->tick(kNow + 61, std::nullopt);
    check(f.broker.cancels == 1, "the unfilled remainder is cancelled after the timeout");
    f.broker.status(o, OrderStatus::Cancelled, 1);
    f.runner->tick(kNow + 62, std::nullopt);
    check(f.runner->phase() == Runner::Phase::Open, "the filled half is managed");
}

void test_entry_rejection() {
    Fixture f;
    f.runner->on_signal(long_signal(), live(28380.75, 28381.0), kNow);
    const Order &o = f.broker.submitted.back();
    f.broker.status(o, OrderStatus::Rejected, 0, "margin");
    f.runner->tick(kNow + 5, std::nullopt);
    check(f.runner->phase() == Runner::Phase::Flat, "a rejected entry leaves the runner flat");
    check(std::abs(f.trader->position()) < 1e-9, "and no position");
}

// ---------- exits ----------------------------------------------------------------------

void test_stop_exit_reduces_only() {
    Fixture f;
    f.open(28381.0);
    check(f.runner->phase() == Runner::Phase::Open, "open after the fill");
    f.runner->tick(kNow + 5, live(28330.5, 28331.0, kNow + 5)); // below the 28331 stop
    check(f.broker.submits == 2, "stop exit sent");
    const Order &x = f.broker.submitted.back();
    check(x.side == Side::Sell && std::abs(x.quantity - 1) < 1e-9, "exit sells exactly the position");
    check(x.type == OrderType::Market, "the stop exits at market");
    check(x.client_key.ends_with(":exit-stop"), "tagged as a stop exit");
    f.broker.ack(x);
    f.broker.fill(x, "x1", 1, 28330.75);
    f.runner->tick(kNow + 6, std::nullopt);
    check(f.runner->phase() == Runner::Phase::Flat, "flat after the stop fills");
    check(std::abs(f.trader->position()) < 1e-9, "position closed");
}

void test_target_exit_is_a_limit() {
    Fixture f;
    f.open(28381.0);
    f.runner->tick(kNow + 5, live(28481.25, 28481.5, kNow + 5)); // at the 28481 target
    check(f.broker.submits == 2, "target exit sent");
    const Order &x = f.broker.submitted.back();
    check(x.type == OrderType::Limit && std::abs(*x.limit_price - 28481.0) < 1e-9, "target is a limit at the target");
    check(x.side == Side::Sell, "selling the long");
}

void test_timed_flatten_is_a_market_reduce_and_survives_kill_switch() {
    Fixture f;
    f.open(28381.0);
    engage_kill_switch(f.dir.kill(), "operator stopped new entries");
    f.runner->tick(kNow + 7200, std::nullopt); // the deadline
    check(f.broker.submits == 2, "flatten sent despite the kill switch");
    const Order &x = f.broker.submitted.back();
    check(x.type == OrderType::Market, "flatten is at market");
    check(std::abs(x.quantity - 1) < 1e-9 && x.side == Side::Sell, "for exactly the open position");
    check(x.client_key.ends_with(":exit-flatten"), "tagged as the flatten");
}

// ---------- safety: stale position, concurrency, overfill, unverifiable -----------------

void test_no_exit_without_a_position() {
    Fixture flat;
    Signal exit = long_signal();
    exit.side = Side::Sell;
    exit.tag = "exit-stop";
    std::string why;
    check(flat.trader->submit_reduce(exit, 1, PriceMark{28330.0, PriceSource::Live, kNow}, kNow + 10, why) ==
              ExecResult::Blocked,
          "an exit with no position is refused");
    check(why == "no position to reduce", "and says there is nothing to reduce");
    check(flat.broker.submits == 0, "nothing sent");

    // A stale stop after the position is already closed: the runner is flat and stays flat.
    Fixture f;
    f.open(28381.0);
    f.runner->tick(kNow + 7200, std::nullopt); // flatten
    const Order &x = f.broker.submitted.back();
    f.broker.ack(x);
    f.broker.fill(x, "f1", 1, 28379.0);
    f.runner->tick(kNow + 7201, std::nullopt);
    check(f.runner->phase() == Runner::Phase::Flat, "flat after the flatten");
    const int before = f.broker.submits;
    f.runner->tick(kNow + 7202, live(28000.0, 28000.25, kNow + 7202)); // would have been far below the stop
    check(f.broker.submits == before, "a late stop signal on a flat book sends nothing");
}

void test_exit_never_exceeds_the_position() {
    Fixture f;
    f.open(28381.0);
    Signal exit = long_signal();
    exit.side = Side::Sell;
    exit.tag = "exit-stop";
    std::string why;
    const auto r = f.trader->submit_reduce(exit, 2, PriceMark{28330.0, PriceSource::Live, kNow}, kNow + 10, why);
    check(r == ExecResult::Blocked, "an exit larger than the position is refused");
    check(why == "reduce quantity exceeds the open position", "and says why");
    check(f.broker.submits == 1, "no order left the building");
}

void test_concurrent_exits_are_refused() {
    Fixture f;
    f.open(28381.0);
    f.runner->tick(kNow + 5, live(28330.5, 28331.0, kNow + 5)); // stop exit working
    check(f.broker.submits == 2, "one exit working");
    // Before that exit fills, the market touches the target: no second exit.
    f.runner->tick(kNow + 6, live(28490.0, 28490.25, kNow + 6));
    check(f.broker.submits == 2, "a second, concurrent exit is not sent");
}

void test_overfill_halts_and_arms_the_kill_switch() {
    Fixture f;
    f.open(28381.0);
    f.runner->tick(kNow + 5, live(28330.5, 28331.0, kNow + 5));
    const Order &x = f.broker.submitted.back();
    f.broker.ack(x);
    f.broker.fill(x, "x1", 2, 28330.75); // broker fills twice what was ordered
    f.runner->tick(kNow + 6, std::nullopt);
    check(f.runner->halted(), "a fill larger than the order halts the runner");
    // The engine refuses to book the excess: the position stays +1 rather than reversing.
    check(std::abs(f.trader->position() - 1) < 1e-9, "the excess fill is not booked, so the position cannot reverse");
    check(f.trader->engine().halted(), "the engine itself fails closed on the overfill");
    check(kill_switch_active(f.dir.kill()), "the halt engages the kill switch");
    const int before = f.broker.submits;
    f.runner->tick(kNow + 7, live(28000.0, 28000.25, kNow + 7));
    check(f.broker.submits == before, "a halted runner sends nothing");
}

void test_disconnect_halts() {
    Fixture f;
    f.open(28381.0);
    f.broker.connected = false;
    f.runner->tick(kNow + 5, std::nullopt);
    check(f.runner->halted(), "a disconnected broker halts the runner");
    check(f.broker.submits == 1, "nothing was sent while disconnected");
    check(kill_switch_active(f.dir.kill()), "and the kill switch is engaged");
}

void test_unverifiable_position_halts() {
    Fixture f;
    f.open(28381.0);
    f.trader->engine().kill("reconciliation mismatch");
    f.runner->tick(kNow + 5, std::nullopt);
    check(f.runner->halted(), "a halted engine halts the runner");
}

// ---------- restart --------------------------------------------------------------------

void test_restart_recovers_the_open_position() {
    TempDir d;
    FakeBroker broker;
    TrialConfig cfg = configured(d);
    ExecLimits limits = exec_limits();
    std::int64_t deadline = kNow + 7200;
    {
        auto journal = std::make_unique<EventJournal>(d.journal());
        PaperTrader t(broker, *journal, limits, cfg, "DUR336102", d.audit());
        t.open();
        t.set_managed_account_verified(true);
        t.engine().reconcile(snap("DUR336102"), kNow);
        Runner r(t, cfg, RunnerRules{}, "2026-12-28", deadline, deadline + 800, d.audit());
        r.on_signal(long_signal(), live(28380.75, 28381.0), kNow);
        const Order &o = broker.submitted.back();
        broker.ack(o);
        broker.fill(o, "e1", 1, 28381.0);
        r.tick(kNow + 1, std::nullopt);
        check(r.phase() == Runner::Phase::Open, "open before the restart");
    }
    {
        auto journal = std::make_unique<EventJournal>(d.journal());
        PaperTrader t(broker, *journal, limits, cfg, "DUR336102", d.audit());
        t.open();
        t.set_managed_account_verified(true);
        t.engine().reconcile(snap("DUR336102", 1), kNow + 60);
        Runner r(t, cfg, RunnerRules{}, "2026-12-28", deadline, deadline + 800, d.audit());
        r.recover(kNow + 60);
        check(r.phase() == Runner::Phase::Open, "the open position is adopted after a restart");
        r.tick(kNow + 70, live(28330.5, 28331.0, kNow + 70));
        check(broker.submits == 2, "the protective stop applies to the recovered position");
    }
}

} // namespace

int main() {
    test_entry_is_a_limit_at_the_touch();
    test_entry_gates();
    test_kill_switch_blocks_entry();
    test_partial_fill_then_entry_timeout();
    test_entry_rejection();
    test_stop_exit_reduces_only();
    test_target_exit_is_a_limit();
    test_timed_flatten_is_a_market_reduce_and_survives_kill_switch();
    test_no_exit_without_a_position();
    test_exit_never_exceeds_the_position();
    test_concurrent_exits_are_refused();
    test_overfill_halts_and_arms_the_kill_switch();
    test_disconnect_halts();
    test_unverifiable_position_halts();
    test_restart_recovers_the_open_position();
    if (failures == 0)
        std::cout << "Paper runner: receipt-time entry, exits, flatten, concurrency, overfill, "
                     "disconnect and restart passed (" << checks << " checks)\n";
    else
        std::cout << failures << " of " << checks << " checks failed\n";
    return failures == 0 ? 0 : 1;
}
