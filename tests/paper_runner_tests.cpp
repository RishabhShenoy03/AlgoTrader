// Receipt-time runner tests: entry gating on a live quote, protective exits, timed flatten,
// position safety on exits, disconnects, restarts and the kill switch. Fake broker only.
#include "PaperRunner.hpp"
#include <cmath>
#include <filesystem>
#include <deque>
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
    std::deque<Order> submitted; // deque: references stay valid as more orders are added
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
    c.window_start_ct = "08:30";
    c.window_end_ct = "14:00";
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

    explicit Fixture(int qty = 1, bool new_journal = true, int outstanding = 2, int max_pos = 0) {
        cfg = configured(dir, qty);
        limits = exec_limits();
        limits.max_outstanding_orders = outstanding;
        limits.max_position_contracts = max_pos > 0 ? max_pos : qty;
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
        runner->tick(kNow + 2, std::nullopt); // places the resting broker stop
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

void test_stop_exit_rests_at_the_broker() {
    Fixture f;
    f.open(28381.0);
    check(f.runner->phase() == Runner::Phase::Open, "open after the fill");
    check(f.broker.submits == 2, "entry plus one resting stop");
    const Order &x = f.broker.submitted.back();
    check(x.type == OrderType::Stop, "the protective exit is a broker-held stop order");
    check(x.stop_price && std::abs(*x.stop_price - 28331.0) < 1e-9, "stop trigger at entry - 50 points");
    check(x.side == Side::Sell && std::abs(x.quantity - 1) < 1e-9, "for exactly the position");
    check(x.client_key.ends_with(":exit-stop"), "tagged as a stop");
    // The feed falling below the stop creates no second order: the broker holds this one.
    f.runner->tick(kNow + 5, live(28300.0, 28300.25, kNow + 5));
    check(f.broker.submits == 2, "no runner-side stop on top of the broker stop");
    f.broker.ack(x);
    f.broker.fill(x, "x1", 1, 28330.75);
    f.runner->tick(kNow + 6, std::nullopt);
    check(f.runner->phase() == Runner::Phase::Flat, "flat after the stop fills");
    check(std::abs(f.trader->position()) < 1e-9, "position closed");
}
void test_target_cancels_the_stop_then_sends_a_limit() {
    Fixture f;
    f.open(28381.0);
    const Order &stop = f.broker.submitted.back();
    f.runner->tick(kNow + 5, live(28481.25, 28481.5, kNow + 5)); // at the 28481 target
    check(f.broker.cancels == 1, "the resting stop is cancelled first");
    check(f.broker.submits == 2, "nothing is sent while the stop is still working");
    f.broker.status(stop, OrderStatus::Cancelled, 0);
    f.runner->tick(kNow + 6, live(28481.25, 28481.5, kNow + 6));
    check(f.broker.submits == 3, "target sent once the stop is terminal");
    const Order &x = f.broker.submitted.back();
    check(x.type == OrderType::Limit && x.limit_price && *x.limit_price == 28481.0, "limit at the target");
    check(x.side == Side::Sell, "selling the long");
    check(x.client_key.ends_with(":exit-target"), "tagged as the target");
}
void test_timed_flatten_cancels_the_stop_then_exits() {
    Fixture f;
    f.open(28381.0);
    const Order &stop = f.broker.submitted.back();
    engage_kill_switch(f.dir.kill(), "operator stopped new entries");
    f.runner->tick(kNow + 7200, std::nullopt); // the deadline
    check(f.broker.cancels == 1, "the stop is cancelled before the flatten");
    check(f.broker.submits == 2, "flatten waits for the stop to be terminal");
    f.broker.status(stop, OrderStatus::Cancelled, 0);
    f.runner->tick(kNow + 7201, std::nullopt);
    check(f.broker.submits == 3, "flatten sent despite the kill switch");
    const Order &x = f.broker.submitted.back();
    check(x.type == OrderType::Market, "flatten is at market");
    check(x.side == Side::Sell && std::abs(x.quantity - 1) < 1e-9, "for exactly the open position");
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
    const Order &stop = f.broker.submitted.back();
    f.runner->tick(kNow + 7200, std::nullopt);
    f.broker.status(stop, OrderStatus::Cancelled, 0);
    f.runner->tick(kNow + 7201, std::nullopt);
    const Order &x = f.broker.submitted.back();
    f.broker.ack(x);
    f.broker.fill(x, "f1", 1, 28379.0);
    f.runner->tick(kNow + 7202, std::nullopt);
    check(f.runner->phase() == Runner::Phase::Flat, "flat after the flatten");
    const int before = f.broker.submits;
    f.runner->tick(kNow + 7203, live(28000.0, 28000.25, kNow + 7203));
    check(f.broker.submits == before, "a late quote on a flat book sends nothing");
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
    check(f.broker.submits == 2, "no order left the building");
}

void test_concurrent_exits_are_refused() {
    Fixture f;
    f.open(28381.0);
    f.runner->tick(kNow + 5, live(28490.0, 28490.25, kNow + 5)); // target touched: cancel stop
    check(f.broker.cancels == 1 && f.broker.submits == 2, "cancel requested, no second exit yet");
    f.runner->tick(kNow + 6, live(28490.0, 28490.25, kNow + 6));
    check(f.broker.submits == 2, "still one exit while the stop is working");
    const Order &stop = f.broker.submitted.back();
    f.broker.status(stop, OrderStatus::Cancelled, 0);
    f.runner->tick(kNow + 7, live(28490.0, 28490.25, kNow + 7));
    check(f.broker.submits == 3, "target sent after the stop is terminal");
    const Order &tgt = f.broker.submitted.back();
    f.broker.ack(tgt);
    f.runner->tick(kNow + 8, live(28490.0, 28490.25, kNow + 8));
    check(f.broker.submits == 3, "no duplicate target while one is working");
}

void test_stop_filling_during_the_cancel_race() {
    Fixture g;
    g.open(28381.0);
    const Order &stop = g.broker.submitted.back();
    g.broker.ack(stop);
    g.runner->tick(kNow + 5, live(28490.0, 28490.25, kNow + 5)); // cancel requested for the target
    g.broker.fill(stop, "race1", 1, 28330.9); // the stop actually fills first
    g.runner->tick(kNow + 6, live(28490.0, 28490.25, kNow + 6));
    check(g.runner->phase() == Runner::Phase::Flat, "a stop fill during the race wins");
    check(g.broker.submits == 2, "no target after the position is gone");
}
void test_overfill_halts_and_arms_the_kill_switch() {
    Fixture f;
    f.open(28381.0);
    const Order &x = f.broker.submitted.back();
    f.broker.ack(x);
    f.broker.fill(x, "x1", 2, 28330.75); // the broker fills twice what was ordered
    f.runner->tick(kNow + 6, std::nullopt);
    check(f.runner->halted(), "a fill larger than the order halts the runner");
    // A local guard cannot undo a broker fill: the full execution is booked, so the ledger now
    // shows the reversed position the broker actually holds.
    check(std::abs(f.trader->position() + 1) < 1e-9, "the full broker-reported execution is booked");
    check(f.trader->engine().reconciliation_required(), "the overfill is flagged for reconciliation");
    check(f.trader->engine().halted(), "the engine halts automated orders on the overfill");
    check(kill_switch_active(f.dir.kill()), "the halt engages the kill switch");
    // A plain snapshot reconcile is not enough: the flag survives it.
    f.trader->engine().reconcile(snap("DUR336102", -1), kNow + 8);
    check(f.trader->engine().reconciliation_required() && f.trader->engine().halted(),
          "reconciliation of the snapshot does not silently clear the overfill flag");
    bool threw = false;
    try { f.trader->engine().resume(); } catch (const std::exception &) { threw = true; }
    check(threw, "resume refuses until the overfill is acknowledged");
    f.trader->engine().acknowledge_reconciliation("operator checked TWS", kNow + 9);
    f.trader->engine().resume();
    check(!f.trader->engine().halted(), "only an explicit acknowledgement clears it");
}
void test_late_fill_after_cancel_request() {
    Fixture f(2);
    f.runner->on_signal(long_signal(), live(28380.75, 28381.0), kNow);
    const Order &o = f.broker.submitted.back();
    f.broker.ack(o);
    f.broker.fill(o, "p1", 1, 28381.0);
    f.runner->tick(kNow + 61, std::nullopt); // cancels the remainder
    check(f.broker.cancels == 1, "cancel requested");
    // The second contract fills before the cancel reaches the broker: within the order, so it
    // is booked and the order ends Filled, not flagged.
    f.broker.fill(o, "late1", 1, 28381.25);
    f.broker.status(o, OrderStatus::Cancelled, 2);
    f.runner->tick(kNow + 62, std::nullopt);
    check(std::abs(f.trader->position() - 2) < 1e-9, "a late fill within the order is booked");
    check(!f.trader->engine().reconciliation_required(), "a fill within the order is not an overfill");
    check(f.runner->phase() == Runner::Phase::Open, "the runner manages the full position");

    // Now a late fill larger than the remainder: flagged, booked in full, halted.
    Fixture g(2);
    g.runner->on_signal(long_signal(), live(28380.75, 28381.0), kNow);
    const Order &e = g.broker.submitted.back();
    g.broker.ack(e);
    g.broker.fill(e, "p1", 1, 28381.0);
    g.runner->tick(kNow + 61, std::nullopt);
    g.broker.fill(e, "late2", 2, 28381.25); // 3 in total for a 2-lot order
    g.runner->tick(kNow + 62, std::nullopt);
    check(std::abs(g.trader->position() - 3) < 1e-9, "the excess late fill is booked in full");
    check(g.trader->engine().reconciliation_required(), "and flagged");
    check(g.runner->halted(), "the runner halts");
}

void test_competing_exits_that_both_fill_are_flagged() {
    // Position limit 2 so the engine will accept two reduce-only exits that each fit on their
    // own; a real broker can still end up with two exits after a reconnect or an external bracket.
    Fixture f(1, true, 4, 2);
    f.open(28381.0);
    // Two reducing exits exist at once at the engine (as if a stop and a target had both been
    // placed): each is a legal reduce-only order for the full position.
    Signal a = long_signal();
    a.side = Side::Sell;
    a.tag = "exit-stop";
    Signal b = a;
    b.tag = "exit-target";
    std::string why;
    const PriceMark mark{28330.0, PriceSource::Live, kNow};
    check(f.trader->submit_reduce(a, 1, mark, kNow + 5, why) == ExecResult::Submitted, "first exit accepted");
    const auto r2 = f.trader->submit_reduce(b, 1, mark, kNow + 5, why);
    if (r2 != ExecResult::Submitted)
        std::cerr << "second exit refused: " << why << "\n";
    check(r2 == ExecResult::Submitted, "second exit accepted by the engine");
    const Order &o1 = f.broker.submitted[f.broker.submitted.size() - 2];
    const Order &o2 = f.broker.submitted.back();
    f.broker.ack(o1);
    f.broker.ack(o2);
    f.broker.fill(o1, "x1", 1, 28330.0);
    check(std::abs(f.trader->position()) < 1e-9, "first exit closes the position");
    f.broker.fill(o2, "x2", 1, 28481.0);
    check(std::abs(f.trader->position() + 1) < 1e-9, "the second fill opens a short that was never intended");
    check(f.trader->engine().reconciliation_required(), "a fill that reverses the position is flagged");
    check(f.trader->engine().halted(), "and stops automated orders");
}

void test_partial_fill_is_protected_while_the_entry_works() {
    Fixture f(2, true, 4);
    check(f.runner->on_signal(long_signal(), live(28381.0, 28381.25), kNow), "entry sent");
    const Order &entry = f.broker.submitted.back();
    f.broker.ack(entry);
    f.broker.fill(entry, "p1", 1, 28381.25); // one contract fills, one still working
    f.runner->tick(kNow + 5, std::nullopt);
    check(f.broker.submits == 2, "a stop is placed for the filled contract at once");
    const Order &stop1 = f.broker.submitted.back();
    check(stop1.type == OrderType::Stop && std::abs(stop1.quantity - 1) < 1e-9 &&
              stop1.client_key.ends_with(":exit-stop"),
          "stop covers exactly the filled quantity while the entry is still working");
    f.broker.ack(stop1);
    // The rest of the entry fills: the stop must grow to the whole position.
    f.broker.fill(entry, "p2", 1, 28381.25);
    f.runner->tick(kNow + 6, std::nullopt);
    if (f.runner->phase() != Runner::Phase::Open)
        std::cerr << "phase=" << static_cast<int>(f.runner->phase()) << " note=" << f.runner->note() << "\n";
    check(f.runner->phase() == Runner::Phase::Open, "entry terminal, position open");
    check(f.broker.cancels == 1, "the one-lot stop is cancelled to be resized");
    check(f.runner->stop_key() == stop1.client_key, "still the same stop until the cancel lands");
    f.broker.status(stop1, OrderStatus::Cancelled, 0);
    f.runner->tick(kNow + 7, std::nullopt);
    check(f.broker.submits == 3, "a replacement stop is sent");
    const Order &stop2 = f.broker.submitted.back();
    check(stop2.type == OrderType::Stop && std::abs(stop2.quantity - 2) < 1e-9, "stop now covers both contracts");
    check(stop2.client_key != stop1.client_key, "a new key, never a reused one");
}

void test_runner_halts_when_the_external_holding_changes() {
    TempDir d;
    FakeBroker broker;
    TrialConfig cfg = configured(d);
    ExecLimits limits = exec_limits();
    ExternalBaseline b;
    b.account_mask = "DU*****02";
    b.account_fingerprint = account_fingerprint("DUR336102");
    b.created_s = b.updated_s = kNow;
    b.note = "test";
    ExternalHolding h;
    h.ticker = 2;
    h.con_id = 265598;
    h.symbol = "AAPL";
    h.sec_type = "STK";
    h.exchange = "NASDAQ";
    h.currency = "USD";
    h.multiplier = 1;
    h.quantity = 1;
    h.mark_price = 344.47;
    h.mark_s = kNow;
    h.mark_source = "live";
    h.verified_s = kNow;
    b.holdings = {h};

    auto journal = std::make_unique<EventJournal>(d.journal());
    PaperTrader t(broker, *journal, limits, cfg, "DUR336102", d.audit());
    t.engine().set_external_baseline(b); // must be set before open()
    t.open();
    t.set_managed_account_verified(true);
    auto with_aapl = [](double qty) {
        BrokerSnapshot s = snap("DUR336102");
        s.positions[2] = qty;
        PositionMeta m;
        m.con_id = 265598;
        m.symbol = "AAPL";
        m.sec_type = "STK";
        m.exchange = "NASDAQ";
        m.currency = "USD";
        m.multiplier = 1;
        s.position_meta[2] = m;
        return s;
    };
    t.engine().reconcile(with_aapl(1), kNow + 1);
    check(!t.engine().halted(), "an approved +1 AAPL reconciles");
    Runner r(t, cfg, RunnerRules{}, "2026-12-28", kNow + 7200, kNow + 8000, d.audit());
    r.tick(kNow + 2, std::nullopt);
    check(!r.halted(), "the runner keeps running on the approved baseline");

    bool threw = false;
    try {
        t.engine().reconcile(with_aapl(2), kNow + 3); // the holding changed unannounced
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "a changed external holding refuses reconciliation");
    check(t.engine().halted(), "and halts the engine");
    r.tick(kNow + 4, std::nullopt);
    check(r.halted(), "the runner halts on the unexplained change");
    check(kill_switch_active(d.kill()), "with the kill switch engaged");
}

void test_disconnect_halts() {
    Fixture f;
    f.open(28381.0);
    f.broker.connected = false;
    f.runner->tick(kNow + 5, std::nullopt);
    check(f.runner->halted(), "a disconnected broker halts the runner");
    check(f.broker.submits == 2, "nothing new was sent while disconnected");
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
    Order stop_order;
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
        r.tick(kNow + 2, std::nullopt); // broker stop placed
        check(r.phase() == Runner::Phase::Open, "open before the restart");
        check(broker.submits == 2 && broker.submitted.back().type == OrderType::Stop, "stop resting at the broker");
        stop_order = broker.submitted.back();
    }
    {
        auto journal = std::make_unique<EventJournal>(d.journal());
        PaperTrader t(broker, *journal, limits, cfg, "DUR336102", d.audit());
        t.open();
        t.set_managed_account_verified(true);
        BrokerSnapshot s = snap("DUR336102", 1);
        OrderState os;
        os.order = stop_order;
        os.order.id = 77; // broker's own id after reconnection
        os.status = OrderStatus::Submitted;
        os.filled_quantity = 0;
        s.open_orders.push_back(os);
        t.engine().reconcile(s, kNow + 60);
        Runner r(t, cfg, RunnerRules{}, "2026-12-28", deadline, deadline + 800, d.audit());
        r.recover(kNow + 60);
        check(r.phase() == Runner::Phase::Open, "the open position is adopted after a restart");
        check(r.stop_key() == stop_order.client_key, "the working stop is adopted, not re-sent");
        r.tick(kNow + 70, live(28330.5, 28331.0, kNow + 70));
        check(broker.submits == 2, "no second stop after the restart");
    }
}

} // namespace

int main() {
    test_entry_is_a_limit_at_the_touch();
    test_entry_gates();
    test_kill_switch_blocks_entry();
    test_partial_fill_then_entry_timeout();
    test_entry_rejection();
    test_stop_exit_rests_at_the_broker();
    test_target_cancels_the_stop_then_sends_a_limit();
    test_timed_flatten_cancels_the_stop_then_exits();
    test_no_exit_without_a_position();
    test_exit_never_exceeds_the_position();
    test_concurrent_exits_are_refused();
    test_stop_filling_during_the_cancel_race();
    test_overfill_halts_and_arms_the_kill_switch();
    test_late_fill_after_cancel_request();
    test_competing_exits_that_both_fill_are_flagged();
    test_partial_fill_is_protected_while_the_entry_works();
    test_runner_halts_when_the_external_holding_changes();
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
