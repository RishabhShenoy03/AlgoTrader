// Receipt-time runner tests: entry gating on a live quote, protective exits, timed flatten,
// position safety on exits, disconnects, restarts and the kill switch. Fake broker only.
#include "PaperRunner.hpp"
#include <cmath>
#include <filesystem>
#include <deque>
#include <set>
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
    bool read_only_mode{false};
    BrokerCallbacks cb;
    int submits{0}, cancels{0};
    std::deque<Order> submitted; // deque: references stay valid as more orders are added
    std::function<void(const Order &)> on_submit;
    void connect() override { connected = true; }
    void disconnect() override { connected = false; }
    bool ready() const override { return connected; }
    bool read_only() const override { return read_only_mode; }
    void submit(const Order &o) override {
        ++submits;
        submitted.push_back(o);
        if (read_only_mode)
            throw std::runtime_error("read-only broker refuses submission");
        if (on_submit)
            on_submit(o);
    }
    void cancel(OrderId) override { ++cancels; }
    void request_snapshot() override {}
    void poll() override {}
    void set_callbacks(BrokerCallbacks c) override { cb = std::move(c); }
    void ack(const Order &o) { cb.on_order({o.id, OrderStatus::Submitted, 0, o.quantity, ""}); }
    std::set<std::string> oca_cancelled;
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
        // IBKR OCA, ocaType 1: when one order in the group executes - in full or in part -
        // the rest of the group is cancelled. Simulated here so the runner can be tested.
        if (!o.oca_group.empty()) {
            for (const auto &sib : submitted) {
                if (sib.client_key == o.client_key || sib.oca_group != o.oca_group)
                    continue;
                if (oca_cancelled.contains(sib.client_key))
                    continue;
                oca_cancelled.insert(sib.client_key);
                cb.on_order({sib.id, OrderStatus::Cancelled, 0, sib.quantity, "oca sibling"});
            }
        }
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
    RunnerRules rules;

    explicit Fixture(int qty = 1, bool new_journal = true, int outstanding = 2, int max_pos = 0,
                     bool oca = false) {
        cfg = configured(dir, qty);
        limits = exec_limits();
        limits.max_outstanding_orders = outstanding;
        limits.max_position_contracts = max_pos > 0 ? max_pos : qty;
        limits.max_order_notional = 60000.0 * qty;
        rules.oca_pair = oca;
        make(new_journal);
    }
    void make(bool new_journal) {
        journal = std::make_unique<EventJournal>(dir.journal());
        trader = std::make_unique<PaperTrader>(broker, *journal, limits, cfg, "DUR336102", dir.audit());
        trader->open();
        trader->set_managed_account_verified(true);
        trader->engine().reconcile(snap("DUR336102", pos), kNow);
        runner = std::make_unique<Runner>(*trader, cfg, rules, "2026-12-28", kNow + 7200, kNow + 8000,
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
    check(!f.runner->on_signal(long_signal(), live(28380.75, 28381.0, kNow + 1), kNow), "future quote is refused");
    check(!f.runner->on_signal(long_signal(kNow + 1), live(28380.75, 28381.0), kNow), "future signal is refused");
    check(!f.runner->on_signal(long_signal(), live(28380.8, 28381.0), kNow), "off-grid quote is refused");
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

void test_oca_pair_rests_stop_and_target_together() {
    Fixture f(1, true, 3, 0, true);
    f.open(28381.0);
    check(f.broker.submits == 3, "entry, stop and target all sent");
    const Order &stop = f.broker.submitted[1];
    const Order &tgt = f.broker.submitted[2];
    check(stop.type == OrderType::Stop && tgt.type == OrderType::Limit, "one stop, one limit target");
    check(!stop.oca_group.empty() && stop.oca_group == tgt.oca_group, "both rest in the same OCA group");
    check(std::abs(*tgt.limit_price - 28481.0) < 1e-9, "target at 2R");
    check(std::abs(stop.quantity - 1) < 1e-9 && std::abs(tgt.quantity - 1) < 1e-9, "each sized to the position");
    f.broker.ack(stop);
    f.broker.ack(tgt);
    f.broker.fill(stop, "s1", 1, 28330.75);
    f.runner->tick(kNow + 3, std::nullopt);
    check(f.runner->phase() == Runner::Phase::Flat, "a stop fill closes the position");
    const auto t = f.trader->engine().find(tgt.client_key);
    check(t && t->status == ExecStatus::Cancelled, "the broker cancelled the target (OCA)");
    check(f.broker.submits == 3, "nothing was re-sent");
    check(!f.trader->engine().reconciliation_required(), "a normal OCA fill is not flagged");
}

void test_oca_target_fill_cancels_the_stop() {
    Fixture f(1, true, 3, 0, true);
    f.open(28381.0);
    const Order &stop = f.broker.submitted[1];
    const Order &tgt = f.broker.submitted[2];
    f.broker.ack(stop);
    f.broker.ack(tgt);
    f.broker.fill(tgt, "t1", 1, 28481.0);
    f.runner->tick(kNow + 3, std::nullopt);
    check(f.runner->phase() == Runner::Phase::Flat, "a target fill closes the position");
    const auto st = f.trader->engine().find(stop.client_key);
    check(st && st->status == ExecStatus::Cancelled, "the stop was cancelled by the OCA group");
    check(f.broker.submits == 3, "nothing was re-sent");
}

void test_oca_partial_target_fill_replaces_the_stop() {
    Fixture f(2, true, 4, 0, true);
    f.open(28381.0);
    const Order &stop = f.broker.submitted[1];
    const Order &tgt = f.broker.submitted[2];
    f.broker.ack(stop);
    f.broker.ack(tgt);
    f.broker.fill(tgt, "t1", 1, 28481.0); // target fills in part: OCA cancels the stop
    const auto st0 = f.trader->engine().find(stop.client_key);
    check(st0 && st0->status == ExecStatus::Cancelled, "a partial target fill cancels the stop");
    f.runner->tick(kNow + 3, std::nullopt);
    check(f.runner->phase() == Runner::Phase::Open, "still open with the remainder");
    check(std::abs(f.trader->position() - 1) < 1e-9, "one contract left");
    check(f.broker.submits == 4, "a new stop is placed for the remainder");
    const Order &stop2 = f.broker.submitted.back();
    check(stop2.type == OrderType::Stop && std::abs(stop2.quantity - 1) < 1e-9, "stop sized to the remainder");
    check(stop2.oca_group == tgt.oca_group, "joins the same OCA group as the working target");
    check(stop2.client_key != stop.client_key, "a fresh key, not the cancelled one");
}

void test_oca_partial_stop_fill_replaces_the_target() {
    Fixture f(2, true, 4, 0, true);
    f.open(28381.0);
    const Order &stop = f.broker.submitted[1];
    const Order &tgt = f.broker.submitted[2];
    f.broker.ack(stop);
    f.broker.ack(tgt);
    f.broker.fill(stop, "s1", 1, 28330.9); // stop fills one of two: OCA cancels the target
    const auto tg0 = f.trader->engine().find(tgt.client_key);
    check(tg0 && tg0->status == ExecStatus::Cancelled, "a partial stop fill cancels the target");
    f.runner->tick(kNow + 3, std::nullopt);
    check(f.runner->phase() == Runner::Phase::Open, "still open with the remainder");
    check(f.broker.submits == 4, "a fresh target is placed for the remainder");
    const Order &tgt2 = f.broker.submitted.back();
    check(tgt2.type == OrderType::Limit && std::abs(tgt2.quantity - 1) < 1e-9, "target sized to the remainder");
    check(tgt2.client_key != tgt.client_key, "under a new key");
}

void test_oca_rejected_stop_halts() {
    Fixture f(1, true, 3, 0, true);
    f.open(28381.0);
    const Order &stop = f.broker.submitted[1];
    const Order &tgt = f.broker.submitted[2];
    f.broker.ack(stop);
    f.broker.ack(tgt);
    f.broker.status(stop, OrderStatus::Rejected, 0, "exchange rejected");
    f.runner->tick(kNow + 3, std::nullopt);
    check(f.runner->halted() && f.runner->halt_reason() == "protective stop rejected",
          "a rejected stop halts the runner");
    check(kill_switch_active(f.dir.kill()), "and engages the kill switch");
    check(f.broker.submits == 3, "nothing re-sent after the rejection");
}

void test_oca_disconnect_leaves_both_at_the_broker() {
    Fixture f(1, true, 3, 0, true);
    f.open(28381.0);
    const Order &stop = f.broker.submitted[1];
    const Order &tgt = f.broker.submitted[2];
    f.broker.ack(stop);
    f.broker.ack(tgt);
    f.broker.connected = false;
    f.runner->tick(kNow + 3, std::nullopt);
    check(f.runner->halted(), "the runner halts on the disconnect");
    check(f.broker.cancels == 0, "it cancels nothing while disconnected");
    const auto st = f.trader->engine().find(stop.client_key);
    const auto tg = f.trader->engine().find(tgt.client_key);
    check(st && st->status == ExecStatus::Acknowledged && tg && tg->status == ExecStatus::Acknowledged,
          "both broker-held orders remain working");
}

void test_oca_flatten_race() {
    Fixture f(1, true, 3, 0, true);
    f.open(28381.0);
    const Order &stop = f.broker.submitted[1];
    const Order &tgt = f.broker.submitted[2];
    f.broker.ack(stop);
    f.broker.ack(tgt);
    f.runner->tick(kNow + 7200, std::nullopt); // deadline: cancel both
    check(f.broker.cancels == 2, "both OCA orders cancelled before flattening");
    check(f.broker.submits == 3, "no flatten while the cancels are in flight");
    // The target fills in the race.
    f.broker.fill(tgt, "race1", 1, 28481.0);
    f.runner->tick(kNow + 7201, std::nullopt);
    check(f.runner->phase() == Runner::Phase::Flat, "the fill in the race wins");
    check(f.broker.submits == 3, "no market flatten after the position is gone");
}

void test_oca_restart_adopts_both_orders() {
    TempDir d;
    FakeBroker broker;
    TrialConfig cfg = configured(d);
    ExecLimits limits = exec_limits();
    std::int64_t deadline = kNow + 7200;
    Order stop_order, target_order;
    {
        auto journal = std::make_unique<EventJournal>(d.journal());
        PaperTrader t(broker, *journal, limits, cfg, "DUR336102", d.audit());
        t.open();
        t.set_managed_account_verified(true);
        t.engine().reconcile(snap("DUR336102"), kNow);
        RunnerRules rules;
        rules.oca_pair = true;
        Runner r(t, cfg, rules, "2026-12-28", deadline, deadline + 800, d.audit());
        r.on_signal(long_signal(), live(28380.75, 28381.0), kNow);
        const Order &o = broker.submitted.back();
        broker.ack(o);
        broker.fill(o, "e1", 1, 28381.0);
        r.tick(kNow + 1, std::nullopt);
        r.tick(kNow + 2, std::nullopt);
        check(broker.submits == 3, "stop and target resting before the restart");
        stop_order = broker.submitted[1];
        target_order = broker.submitted[2];
    }
    {
        auto journal = std::make_unique<EventJournal>(d.journal());
        PaperTrader t(broker, *journal, limits, cfg, "DUR336102", d.audit());
        t.open();
        t.set_managed_account_verified(true);
        BrokerSnapshot s = snap("DUR336102", 1);
        OrderState a, b;
        a.order = stop_order;
        a.order.id = 81;
        a.status = OrderStatus::Submitted;
        b.order = target_order;
        b.order.id = 82;
        b.status = OrderStatus::Submitted;
        s.open_orders.push_back(a);
        s.open_orders.push_back(b);
        t.engine().reconcile(s, kNow + 60);
        RunnerRules rules;
        rules.oca_pair = true;
        Runner r(t, cfg, rules, "2026-12-28", deadline, deadline + 800, d.audit());
        r.recover(kNow + 60);
        check(r.phase() == Runner::Phase::Open, "position recovered after the restart");
        check(r.stop_key() == stop_order.client_key, "the working stop is adopted");
        r.tick(kNow + 70, std::nullopt);
        check(broker.submits == 3, "neither order is re-sent after the restart");
    }
}

void test_disconnect_halts() {
    Fixture f;
    f.open(28381.0);
    f.broker.connected = false;
    f.runner->tick(kNow + 5, std::nullopt);
    check(f.runner->halted(), "a disconnected broker stops the runner");
    check(f.broker.submits == 2, "nothing new was sent while disconnected");
    check(f.runner->disconnected(), "and it knows the loss was a transport one");
    check(!kill_switch_active(f.dir.kill()),
          "a transport loss alone does not trip the operator kill switch");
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


// ---------- reconnect recovery after the scheduled gateway restart ---------------------

BrokerSnapshot reconnect_snapshot(double pos, std::vector<OrderState> open = {},
                                 std::vector<Fill> exec = {}) {
    BrokerSnapshot s = snap("DUR336102", pos);
    s.open_orders = std::move(open);
    s.executions = std::move(exec);
    return s;
}

OrderState working_order(const Order &o, double broker_id, double filled = 0) {
    OrderState os;
    os.order = o;
    os.order.id = broker_id;
    os.status = OrderStatus::Submitted;
    os.filled_quantity = filled;
    return os;
}

void test_reconnect_books_a_stop_fill_during_disconnect() {
    Fixture f;
    f.open(28381.0);
    const Order &stop = f.broker.submitted.back();
    f.broker.ack(stop);
    f.broker.connected = false;
    f.runner->tick(kNow + 5, std::nullopt);
    check(f.runner->halted() && f.runner->disconnected(), "disconnected");
    // The stop filled at the broker while no callback could reach the runner.
    Fill fill;
    fill.execution_id = "disc-fill-1";
    fill.order_id = 501;             // the broker's id after the restart
    fill.ticker = 1;
    fill.side = Side::Sell;
    fill.quantity = 1;
    fill.price = 28330.75;
    fill.client_key = stop.client_key;
    BrokerSnapshot s = reconnect_snapshot(0, {}, {fill});
    f.broker.connected = true;
    check(f.runner->recover_on_reconnect(s, kNow + 120), "a stop fill during the disconnect recovers");
    check(!f.runner->halted(), "not halted after the fill is booked from executions");
    check(f.runner->phase() == Runner::Phase::Flat, "flat because the broker's execution was booked");
    check(std::abs(f.trader->position()) < 1e-9, "the position is closed");
    const auto st = f.trader->engine().find(stop.client_key);
    check(st && st->status == ExecStatus::Filled, "the stop is Filled from the recovered execution");
    check(f.broker.submits == 2, "no order resent or replaced");
    check(!kill_switch_active(f.dir.kill()), "no kill switch on a clean reconciliation");
}

void test_reconnect_entry_fill_gets_a_stop() {
    Fixture f;
    check(f.runner->on_signal(long_signal(), live(28380.75, 28381.0), kNow), "entry sent");
    const Order &entry = f.broker.submitted.back();
    f.broker.ack(entry);
    f.broker.connected = false;
    f.runner->tick(kNow + 5, std::nullopt);
    // The entry filled while the runner was disconnected; no stop had ever been sent.
    Fill fill;
    fill.execution_id = "disc-entry-fill";
    fill.order_id = 601;
    fill.ticker = 1;
    fill.side = Side::Buy;
    fill.quantity = 1;
    fill.price = 28381.0;
    fill.client_key = entry.client_key;
    BrokerSnapshot s = reconnect_snapshot(1, {}, {fill});
    f.broker.connected = true;
    check(f.runner->recover_on_reconnect(s, kNow + 120), "an entry fill during the disconnect recovers");
    check(f.runner->phase() == Runner::Phase::Open, "open position adopted");
    check(std::abs(f.trader->position() - 1) < 1e-9, "position is one");
    check(f.broker.submits == 2, "exactly one protective stop is placed for the new position");
    const Order &stop = f.broker.submitted.back();
    check(stop.type == OrderType::Stop && std::abs(stop.quantity - 1) < 1e-9,
          "the stop covers the position");
    check(stop.stop_price && std::abs(*stop.stop_price - 28331.0) < 1e-9, "at entry - 50 points");
    check(f.runner->halted() == false && !f.runner->recovery_failed(), "usable again");
    f.runner->tick(kNow + 121, std::nullopt);
    check(f.broker.submits == 2, "the next tick sends no second stop");
}

void test_reconnect_missing_stop_halts_and_is_not_replaced() {
    Fixture f;
    f.open(28381.0);
    const Order &stop = f.broker.submitted.back();
    f.broker.ack(stop);
    f.broker.connected = false;
    f.runner->tick(kNow + 5, std::nullopt);
    BrokerSnapshot s = reconnect_snapshot(1); // position still there, no open orders, no executions
    f.broker.connected = true;
    check(!f.runner->recover_on_reconnect(s, kNow + 120), "a stop missing from the snapshot is not accepted");
    check(f.runner->halted(), "the runner stays halted");
    check(f.runner->recovery_failed(), "and marks the reconciliation failed");
    check(f.runner->halt_reason().find("recovery failed") != std::string::npos, "with a reason");
    check(kill_switch_active(f.dir.kill()), "and alerts through the kill switch file");
    check(f.broker.submits == 2, "no replacement stop is sent merely because the state is unknown");
    const auto st = f.trader->engine().find(stop.client_key);
    check(st && st->status == ExecStatus::Quarantined, "the journaled stop is quarantined, not rewritten");
    // A late acknowledgement alone does not clear the halt or cause a resend.
    f.broker.ack(stop);
    check(f.runner->halted() && f.runner->recovery_failed(), "a late acknowledgement leaves it halted");
    check(!f.runner->recover_on_reconnect(reconnect_snapshot(1, {working_order(stop, 702)}), kNow + 150),
          "a later snapshot cannot clear a failed reconciliation automatically");
    check(f.broker.submits == 2, "still nothing resent");
}

void test_reconnect_cancelled_stop_halts() {
    Fixture f;
    f.open(28381.0);
    const Order &stop = f.broker.submitted.back();
    f.broker.ack(stop);
    f.runner->tick(kNow + 5, live(28481.25, 28481.5, kNow + 5)); // target touched: cancel stop
    f.broker.status(stop, OrderStatus::Cancelled, 0);
    f.broker.connected = false;
    f.runner->tick(kNow + 6, std::nullopt);
    BrokerSnapshot s = reconnect_snapshot(1);
    f.broker.connected = true;
    check(!f.runner->recover_on_reconnect(s, kNow + 120), "a cancelled stop stops the recovery");
    check(f.runner->halted() && f.runner->recovery_failed(), "halted with a failed reconciliation");
    check(kill_switch_active(f.dir.kill()), "and alerted");
    check(f.broker.submits == 2, "no target and no replacement stop are sent");
    check(f.runner->halt_reason().find("cancelled") != std::string::npos, "the reason names the cancelled stop");
}

void test_reconnect_late_ack_does_not_clear_a_halt() {
    Fixture f;
    check(f.runner->on_signal(long_signal(), live(28380.75, 28381.0), kNow), "entry sent");
    const Order &entry = f.broker.submitted.back(); // deliberately not acknowledged
    f.broker.connected = false;
    f.runner->tick(kNow + 5, std::nullopt);
    BrokerSnapshot s = reconnect_snapshot(0); // broker does not show it and reports no execution
    f.broker.connected = true;
    check(!f.runner->recover_on_reconnect(s, kNow + 120), "an unacknowledged order not in the snapshot fails");
    check(f.runner->halted() && kill_switch_active(f.dir.kill()), "halted and alerted");
    check(f.broker.submits == 1, "the entry is not resent");
    f.broker.ack(entry); // the late acknowledgement arrives now
    const auto e = f.trader->engine().find(entry.client_key);
    check(e && e->status == ExecStatus::Acknowledged, "the late ack updates the journaled status");
    check(f.runner->halted() && f.runner->recovery_failed(), "but the runner stays halted");
    check(f.broker.submits == 1, "and nothing is resent");
}

void test_reconnect_adopts_a_late_acknowledged_entry_from_a_fresh_snapshot() {
    Fixture f;
    check(f.runner->on_signal(long_signal(), live(28380.75, 28381.0), kNow), "entry sent");
    const Order &entry = f.broker.submitted.back(); // no ack before the disconnect
    f.broker.connected = false;
    f.runner->tick(kNow + 5, std::nullopt);
    BrokerSnapshot s = reconnect_snapshot(0, {working_order(entry, 801)});
    f.broker.connected = true;
    check(f.runner->recover_on_reconnect(s, kNow + 120), "a snapshot that shows the order working recovers");
    check(f.runner->phase() == Runner::Phase::Entering, "back in Entering");
    check(f.broker.submits == 1, "the entry is adopted, not resent");
    const auto e = f.trader->engine().find(entry.client_key);
    check(e && e->status == ExecStatus::Acknowledged, "adopted as acknowledged");
    f.broker.ack(entry); // a duplicate/late acknowledgement is harmless
    f.broker.fill(entry, "entry-fill", 1, 28381.0);
    f.runner->tick(kNow + 130, std::nullopt);
    f.runner->tick(kNow + 131, std::nullopt);
    check(std::abs(f.trader->position() - 1) < 1e-9, "the fill is booked after recovery");
    check(f.broker.submits == 2 && f.broker.submitted.back().type == OrderType::Stop,
          "the protective stop follows the recovered entry");
}

void test_reconnect_repeated_snapshots_are_safe() {
    Fixture f;
    f.open(28381.0);
    const Order &stop = f.broker.submitted.back();
    f.broker.ack(stop);
    f.broker.connected = false;
    f.runner->tick(kNow + 5, std::nullopt);
    f.broker.connected = true;
    check(f.runner->recover_on_reconnect(reconnect_snapshot(1, {working_order(stop, 701)}), kNow + 120),
          "first reconnect recovers");
    check(f.runner->phase() == Runner::Phase::Open && !f.runner->halted(), "open and usable");
    check(f.broker.submits == 2, "nothing sent on recovery");
    f.broker.connected = false;
    f.runner->tick(kNow + 130, std::nullopt);
    f.broker.connected = true;
    check(f.runner->recover_on_reconnect(reconnect_snapshot(1, {working_order(stop, 702)}), kNow + 240),
          "a second reconnect recovers again");
    check(f.broker.submits == 2, "still no orders sent");
    check(f.runner->phase() == Runner::Phase::Open, "still open");
    f.runner->tick(kNow + 241, std::nullopt);
    check(f.broker.submits == 2, "ticks after recovery do not duplicate the stop");
    check(!kill_switch_active(f.dir.kill()), "no alert on clean recoveries");
}

void test_reconnect_incomplete_snapshot_is_refused() {
    Fixture f;
    f.open(28381.0);
    const Order &stop = f.broker.submitted.back();
    f.broker.ack(stop);
    f.broker.connected = false;
    f.runner->tick(kNow + 5, std::nullopt);
    BrokerSnapshot s = reconnect_snapshot(1, {working_order(stop, 703)});
    s.executions_complete = false;
    f.broker.connected = true;
    check(!f.runner->recover_on_reconnect(s, kNow + 120), "an incomplete execution history is refused");
    check(f.runner->halted() && f.runner->recovery_failed(), "halted and marked failed");
    check(kill_switch_active(f.dir.kill()), "alerted");
    check(f.broker.submits == 2, "nothing sent");
}



// ---------- recovery guards: disarmed / read-only, full coverage, operator halts ----------

void test_disarmed_recovery_cannot_send_a_missing_stop() {
    // A position whose entry filled with no stop ever journaled: armed=no must not attempt an order.
    TempDir d;
    FakeBroker broker;
    TrialConfig cfg = configured(d);
    ExecLimits limits = exec_limits();
    {
        auto journal = std::make_unique<EventJournal>(d.journal());
        PaperTrader t(broker, *journal, limits, cfg, "DUR336102", d.audit());
        t.open();
        t.set_managed_account_verified(true);
        t.engine().reconcile(snap("DUR336102"), kNow);
        Runner r(t, cfg, RunnerRules{}, "2026-12-28", kNow + 7200, kNow + 8000, d.audit());
        check(r.on_signal(long_signal(), live(28380.75, 28381.0), kNow), "entry sent");
        const Order &e = broker.submitted.back();
        broker.ack(e);
        broker.fill(e, "pre-fill", 1, 28381.0); // filled with no stop ever sent
    }
    check(broker.submits == 1, "one entry, no stop before the restart");
    TrialConfig disarmed = cfg;
    disarmed.armed = false;
    auto journal = std::make_unique<EventJournal>(d.journal());
    PaperTrader t(broker, *journal, limits, disarmed, "DUR336102", d.audit());
    t.open();
    t.set_managed_account_verified(true);
    Runner r(t, disarmed, RunnerRules{}, "2026-12-28", kNow + 7200, kNow + 8000, d.audit());
    broker.connected = false;
    r.tick(kNow + 10, std::nullopt); // transport loss -> suspended
    broker.connected = true;
    check(!r.recover_on_reconnect(snap("DUR336102", 1), kNow + 60),
          "disarmed recovery cannot establish the missing stop");
    check(r.halted() && r.recovery_failed(), "halted and marked failed");
    check(r.halt_reason().find("disarmed") != std::string::npos,
          "the reason names the disarmed configuration: " + r.halt_reason());
    check(r.halt_reason().find("no order was sent") != std::string::npos, "and says nothing was sent");
    check(broker.submits == 1 && broker.cancels == 0, "no submit, modify or cancel reached the broker");
    check(kill_switch_active(d.kill()), "alerts through the kill switch file");
}

void test_read_only_recovery_cannot_send_a_missing_stop() {
    Fixture f;
    check(f.runner->on_signal(long_signal(), live(28380.75, 28381.0), kNow), "entry sent");
    const Order &entry = f.broker.submitted.back();
    f.broker.ack(entry);
    f.broker.read_only_mode = true; // the broker session is now read-only (e.g. mnq_runner's adapter)
    f.broker.connected = false;
    f.runner->tick(kNow + 5, std::nullopt);
    Fill fill;
    fill.execution_id = "ro-entry-fill";
    fill.order_id = 611;
    fill.ticker = 1;
    fill.side = Side::Buy;
    fill.quantity = 1;
    fill.price = 28381.0;
    fill.client_key = entry.client_key;
    f.broker.connected = true;
    check(!f.runner->recover_on_reconnect(reconnect_snapshot(1, {}, {fill}), kNow + 120),
          "a read-only session cannot establish the missing stop");
    check(f.runner->halted() && f.runner->recovery_failed(), "halted and marked failed");
    check(f.runner->halt_reason().find("read-only") != std::string::npos,
          "the reason names the read-only session: " + f.runner->halt_reason());
    check(f.runner->halt_reason().find("no order was sent") != std::string::npos, "and says nothing was sent");
    check(f.broker.submits == 1 && f.broker.cancels == 0, "no submit, modify or cancel was even attempted");
    check(std::abs(f.trader->position() - 1) < 1e-9, "the verified position is still open and unprotected");
    check(kill_switch_active(f.dir.kill()), "alerts through the kill switch file");
}

void test_reconnect_partial_stop_coverage_halts() {
    Fixture f(2, true, 4, 0, false);
    check(f.runner->on_signal(long_signal(), live(28381.0, 28381.25), kNow), "qty-2 entry sent");
    const Order &entry = f.broker.submitted.back();
    f.broker.ack(entry);
    f.broker.fill(entry, "p1", 1, 28381.25); // partial fill: one contract
    f.runner->tick(kNow + 1, std::nullopt);
    check(f.broker.submits == 2, "a stop was placed for the filled contract");
    const Order &stop = f.broker.submitted.back();
    check(stop.type == OrderType::Stop && std::abs(stop.quantity - 1) < 1e-9, "stop covers one");
    f.broker.ack(stop);
    f.broker.connected = false;
    f.runner->tick(kNow + 2, std::nullopt);
    // The second entry contract fills while disconnected: position 2, stop still 1.
    Fill fill2;
    fill2.execution_id = "p2";
    fill2.order_id = 606;
    fill2.ticker = 1;
    fill2.side = Side::Buy;
    fill2.quantity = 1;
    fill2.price = 28381.25;
    fill2.client_key = entry.client_key;
    BrokerSnapshot s = reconnect_snapshot(2, {working_order(stop, 710)}, {fill2});
    f.broker.connected = true;
    check(!f.runner->recover_on_reconnect(s, kNow + 120),
          "a stop covering only part of the position is not accepted");
    check(f.runner->halted() && f.runner->recovery_failed(), "halted, protection incomplete");
    check(f.runner->halt_reason().find("covers only") != std::string::npos,
          "the reason states the shortfall: " + f.runner->halt_reason());
    check(f.broker.submits == 2 && f.broker.cancels == 0,
          "no resize, replacement or cancel is sent automatically");
    check(kill_switch_active(f.dir.kill()), "alerted");
}

void test_reconnect_requires_the_working_stop_to_match_the_journal() {
    // Side.
    {
        Fixture f;
        f.open(28381.0);
        const Order &stop = f.broker.submitted.back();
        f.broker.ack(stop);
        f.broker.connected = false;
        f.runner->tick(kNow + 5, std::nullopt);
        OrderState os = working_order(stop, 901);
        os.order.side = Side::Buy; // a long's protective stop must be a sell
        f.broker.connected = true;
        check(!f.runner->recover_on_reconnect(reconnect_snapshot(1, {os}), kNow + 120),
              "a stop on the wrong side fails recovery");
        check(f.runner->halt_reason().find("side") != std::string::npos,
              "the reason names the side");
        check(f.broker.submits == 2 && f.runner->halted() && f.runner->recovery_failed(),
              "halted and nothing sent");
    }
    // Contract.
    {
        Fixture f;
        f.open(28381.0);
        const Order &stop = f.broker.submitted.back();
        f.broker.ack(stop);
        f.broker.connected = false;
        f.runner->tick(kNow + 5, std::nullopt);
        OrderState os = working_order(stop, 902);
        os.order.ticker = 2; // another contract
        f.broker.connected = true;
        check(!f.runner->recover_on_reconnect(reconnect_snapshot(1, {os}), kNow + 120),
              "a stop for another contract fails recovery");
        check(f.runner->halt_reason().find("contract") != std::string::npos,
              "the reason names the contract");
        check(f.broker.submits == 2, "no replacement sent");
    }
    // Stop price.
    {
        Fixture f;
        f.open(28381.0);
        const Order &stop = f.broker.submitted.back();
        f.broker.ack(stop);
        f.broker.connected = false;
        f.runner->tick(kNow + 5, std::nullopt);
        OrderState os = working_order(stop, 903);
        os.order.stop_price = *os.order.stop_price + 0.25;
        f.broker.connected = true;
        check(!f.runner->recover_on_reconnect(reconnect_snapshot(1, {os}), kNow + 120),
              "a stop at another price fails recovery");
        check(f.runner->halt_reason().find("stop price") != std::string::npos,
              "the reason names the stop price");
        check(f.broker.submits == 2, "no replacement sent");
    }
}

void test_reconnect_checks_oca_pair_details() {
    // Matching pair: both adopted, nothing re-sent.
    {
        Fixture f(1, true, 3, 0, true);
        f.open(28381.0);
        const Order &stop = f.broker.submitted[1];
        const Order &tgt = f.broker.submitted[2];
        f.broker.ack(stop);
        f.broker.ack(tgt);
        f.broker.connected = false;
        f.runner->tick(kNow + 5, std::nullopt);
        f.broker.connected = true;
        check(f.runner->recover_on_reconnect(
                  reconnect_snapshot(1, {working_order(stop, 911), working_order(tgt, 912)}), kNow + 120),
              "an intact OCA pair recovers");
        check(f.runner->phase() == Runner::Phase::Open && f.broker.submits == 3,
              "both legs adopted, none re-sent");
        f.runner->tick(kNow + 121, std::nullopt);
        check(f.broker.submits == 3, "the next tick sends no new OCA leg");
    }
    // One leg in another OCA group: reconciliation fails.
    {
        Fixture f(1, true, 3, 0, true);
        f.open(28381.0);
        const Order &stop = f.broker.submitted[1];
        const Order &tgt = f.broker.submitted[2];
        f.broker.ack(stop);
        f.broker.ack(tgt);
        f.broker.connected = false;
        f.runner->tick(kNow + 5, std::nullopt);
        OrderState ot = working_order(tgt, 914);
        ot.order.oca_group = "another-group";
        f.broker.connected = true;
        check(!f.runner->recover_on_reconnect(
                  reconnect_snapshot(1, {working_order(stop, 913), ot}), kNow + 120),
              "a mismatched OCA group fails recovery");
        check(f.runner->halt_reason().find("OCA") != std::string::npos, "the reason names the OCA group");
        check(f.broker.submits == 3 && f.broker.cancels == 0 && f.runner->halted(),
              "halted; nothing sent or cancelled");
    }
}

void test_reconnect_does_not_clear_the_kill_switch() {
    Fixture f;
    f.open(28381.0);
    const Order &stop = f.broker.submitted.back();
    f.broker.ack(stop);
    f.broker.connected = false;
    f.runner->tick(kNow + 5, std::nullopt);
    engage_kill_switch(f.dir.kill(), "operator kill switch");
    f.broker.connected = true;
    check(!f.runner->recover_on_reconnect(reconnect_snapshot(1, {working_order(stop, 921)}), kNow + 120),
          "an engaged kill switch blocks clean recovery");
    check(f.runner->halted() && f.runner->recovery_failed(), "stays halted");
    check(kill_switch_active(f.dir.kill()), "the kill switch file is left in place");
    check(f.runner->halt_reason().find("kill switch") != std::string::npos, "the reason names the kill switch");
    check(f.broker.submits == 2 && f.broker.cancels == 0, "no orders");
}

void test_reconnect_does_not_clear_an_operator_engine_halt() {
    Fixture f;
    f.open(28381.0);
    const Order &stop = f.broker.submitted.back();
    f.broker.ack(stop);
    f.broker.connected = false;
    f.runner->tick(kNow + 5, std::nullopt);
    f.trader->engine().kill("operator halt");
    f.broker.connected = true;
    check(!f.runner->recover_on_reconnect(reconnect_snapshot(1, {working_order(stop, 922)}), kNow + 120),
          "an independent engine halt blocks clean recovery");
    check(f.trader->engine().halted(), "the engine stays halted");
    check(f.trader->engine().operator_halt(), "the operator-halt flag is set");
    check(f.runner->halted() && f.runner->recovery_failed(), "runner stays halted");
    check(f.runner->halt_reason().find("operator halt") != std::string::npos,
          "the reason names the operator halt: " + f.runner->halt_reason());
    check(f.broker.submits == 2 && f.broker.cancels == 0, "no orders");
}


void test_read_only_recovery_never_cancels_the_resting_stop() {
    Fixture f;
    f.open(28381.0);
    const Order &stop = f.broker.submitted.back();
    f.broker.ack(stop);
    f.broker.connected = false;
    f.runner->tick(kNow + 5, std::nullopt);
    f.broker.read_only_mode = true;
    f.broker.connected = true;
    check(f.runner->recover_on_reconnect(reconnect_snapshot(1, {working_order(stop, 931)}), kNow + 120),
          "a verified working stop needs no order, so recovery can adopt it read-only");
    check(f.broker.submits == 2 && f.broker.cancels == 0, "recovery itself sent and cancelled nothing");
    f.runner->tick(kNow + 7200, std::nullopt); // deadline would normally cancel the stop to flatten
    check(f.broker.cancels == 0 && f.broker.submits == 2, "a read-only session cannot cancel or flatten");
    check(f.runner->halted() && f.runner->halt_reason().find("read-only") != std::string::npos,
          "it halts naming the read-only session: " + f.runner->halt_reason());
    check(f.trader->engine().find(stop.client_key)->status == ExecStatus::Acknowledged,
          "the stop stays untouched at the broker");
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
    test_oca_pair_rests_stop_and_target_together();
    test_oca_target_fill_cancels_the_stop();
    test_oca_partial_target_fill_replaces_the_stop();
    test_oca_partial_stop_fill_replaces_the_target();
    test_oca_rejected_stop_halts();
    test_oca_disconnect_leaves_both_at_the_broker();
    test_oca_flatten_race();
    test_oca_restart_adopts_both_orders();
    test_disconnect_halts();
    test_unverifiable_position_halts();
    test_restart_recovers_the_open_position();
    test_reconnect_books_a_stop_fill_during_disconnect();
    test_reconnect_entry_fill_gets_a_stop();
    test_reconnect_missing_stop_halts_and_is_not_replaced();
    test_reconnect_cancelled_stop_halts();
    test_reconnect_late_ack_does_not_clear_a_halt();
    test_reconnect_adopts_a_late_acknowledged_entry_from_a_fresh_snapshot();
    test_reconnect_repeated_snapshots_are_safe();
    test_reconnect_incomplete_snapshot_is_refused();
    test_disarmed_recovery_cannot_send_a_missing_stop();
    test_read_only_recovery_cannot_send_a_missing_stop();
    test_reconnect_partial_stop_coverage_halts();
    test_reconnect_requires_the_working_stop_to_match_the_journal();
    test_reconnect_checks_oca_pair_details();
    test_reconnect_does_not_clear_the_kill_switch();
    test_reconnect_does_not_clear_an_operator_engine_halt();
    test_read_only_recovery_never_cancels_the_resting_stop();
    if (failures == 0)
        std::cout << "Paper runner: receipt-time entry, exits, flatten, concurrency, overfill, "
                     "disconnect and restart passed (" << checks << " checks)\n";
    else
        std::cout << failures << " of " << checks << " checks failed\n";
    return failures == 0 ? 0 : 1;
}

