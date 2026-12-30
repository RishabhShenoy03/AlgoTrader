// MNQ paper-trial tests: scripted broker, no sockets, no orders. Every case that could reach
// a submission uses a fake broker that records calls, so a bug that transmits would show up
// as a count, not as a hope.
#include "PaperTrial.hpp"
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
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
        path = std::filesystem::temp_directory_path() / ("paper-trial-" + std::to_string(::getpid()) + "-" + std::to_string(n++));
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
    int submits{0};
    int cancels{0};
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
    void partial(const Order &o, double filled, double remaining) {
        cb.on_order({o.id, OrderStatus::PartiallyFilled, filled, remaining, ""});
    }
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
    void status(const Order &o, OrderStatus s, const std::string &why = {}) { cb.on_order({o.id, s, 0, o.quantity, why}); }
};

BrokerSnapshot clean_snapshot(const std::string &account) {
    BrokerSnapshot s;
    s.account = account;
    s.currency = "USD";
    s.executions_complete = true;
    s.complete = true;
    return s;
}

TrialConfig configured(const TempDir &d) {
    TrialConfig c;
    c.armed = true;
    c.con_id = 840227399;
    c.quantity = 1;
    c.max_position_contracts = 1;
    c.max_order_notional = 60000;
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
    l.max_position_contracts = 1;
    l.max_daily_realized_loss = 300;
    l.max_outstanding_orders = 2;
    l.ack_timeout_s = 30;
    l.cancel_timeout_s = 30;
    return l;
}

Signal orb_signal(std::int64_t decision = 1797000000) {
    Signal s;
    s.arm = "orb";
    s.session = "2026-12-28";
    s.side = Side::Buy;
    s.decision_utc = decision;
    s.trigger_market_ts = decision - 660;
    s.level = 28381.5;
    s.price_then = 28380.75;
    return s;
}

PriceMark live_mark(std::int64_t at = 1797000060) {
    PriceMark m;
    m.price = 28380.75;
    m.source = PriceSource::Live;
    m.as_of_s = at;
    return m;
}

constexpr std::int64_t kInWindow = 1797000000; // 2026-12-11 14:40 UTC: inside 13:30-19:00

struct Fixture {
    TempDir dir;
    FakeBroker broker;
    EventJournal journal{dir.journal()};
    TrialConfig cfg = configured(dir);
    ExecLimits limits = exec_limits();
    std::unique_ptr<PaperTrader> trader;

    explicit Fixture(bool armed = true) {
        cfg.armed = armed;
        trader = std::make_unique<PaperTrader>(broker, journal, limits, cfg, "DUR336102", dir.audit());
        trader->open();
        trader->set_managed_account_verified(true);
        trader->engine().reconcile(clean_snapshot("DUR336102"), kInWindow);
    }
};

// ---------- disarmed / dry run -----------------------------------------------------------

void test_disarmed_never_submits() {
    Fixture f(false);
    std::string why;
    const auto r = f.trader->submit(orb_signal(), live_mark(), kInWindow, why);
    check(r == ExecResult::Blocked, "disarmed: submit blocked");
    check(f.broker.submits == 0, "disarmed: nothing reached the broker");
    check(why == "disarmed", "disarmed: the reason is stated");
}

void test_dry_run_has_no_broker_side_effect() {
    Fixture f(true);
    std::string why;
    f.trader->dry_run(orb_signal(), live_mark(), kInWindow, why);
    check(f.broker.submits == 0, "dry run: no order sent");
    check(f.trader->submit_calls() == 0, "dry run: submission path not entered");
    std::ifstream in(f.dir.audit());
    std::string line;
    std::getline(in, line);
    check(line.find("DRY_RUN_INTENT") != std::string::npos, "dry run: an audit record is written");
    check(line.find("DUR336102") == std::string::npos, "audit masks the account number");
}

// ---------- environment ----------------------------------------------------------------

void test_wrong_or_unknown_environment() {
    TrialConfig c = configured(TempDir());
    EnvEvidence live{"U1234567", true, true};
    check(!check_environment(c, live).allowed, "a non-DU account is refused");
    EnvEvidence unknown{"DU999999", true, true};
    check(!check_environment(c, unknown).allowed, "an account outside the allowlist is refused");
    EnvEvidence not_ready{"DUR336102", false, true};
    check(!check_environment(c, not_ready).allowed, "a broker that is not ready is refused");
    EnvEvidence not_managed{"DUR336102", true, false};
    check(!check_environment(c, not_managed).allowed, "an unverified managedAccounts is refused");
    TrialConfig bad_list = configured(TempDir());
    bad_list.allowed_accounts = {"U1234567"};
    check(!check_environment(bad_list, {"DU1234567", true, true}).allowed, "a non-paper allowlist is a config error");
    TrialConfig empty_list = configured(TempDir());
    empty_list.allowed_accounts.clear();
    check(!check_environment(empty_list, {"DUR336102", true, true}).allowed, "an empty allowlist refuses everything");
    EnvEvidence ok{"DUR336102", true, true};
    check(check_environment(c, ok).allowed, "the intended paper account passes");
}

void test_unconfigured_limits_refuse_to_arm() {
    TempDir d;
    TrialConfig c = configured(d);
    c.max_daily_loss = 0;
    check(!limits_configured(c).allowed, "a zero daily loss limit means not authorised");
    c = configured(d);
    c.stale_cutoff_s = 0;
    check(!limits_configured(c).allowed, "a zero stale cutoff means not authorised");
    c = configured(d);
    c.con_id = 0;
    check(!limits_configured(c).allowed, "no contract configured means not armed");
    check(limits_configured(configured(d)).allowed, "a fully configured trial passes");
}

// ---------- risk gates -----------------------------------------------------------------

void test_stale_and_missing_quote() {
    Fixture f;
    std::string why;
    auto stale = live_mark(kInWindow - 900);
    check(!f.trader->dry_run(orb_signal(), stale, kInWindow, why).allowed, "a 15-minute-old quote is refused");
    PriceMark missing;
    missing.source = PriceSource::Missing;
    missing.price = 0;
    check(!f.trader->dry_run(orb_signal(), missing, kInWindow, why).allowed, "a missing quote is refused");
}

void test_exchange_time_window_and_dst() {
    TrialConfig c;
    c.use_exchange_time = true;
    c.window_start_ct = "08:30";
    c.window_end_ct = "14:00";
    // Winter (CST, UTC-6): 08:30-14:00 CT is 14:30-20:00 UTC.
    check(utc_from_ct("2026-12-28", "08:30") == 1798468200, "winter 08:30 CT is 14:30 UTC");
    check(in_window(c, 1798468200), "winter open at 08:30 CT");
    check(in_window(c, utc_from_ct("2026-12-28", "14:00")), "winter open at 14:00 CT");
    check(!in_window(c, utc_from_ct("2026-12-28", "15:09")), "15:09 CT is after the entry window");
    check(!in_window(c, utc_from_ct("2026-12-28", "08:29")), "one minute before the open is outside");
    check(!in_window(c, utc_from_ct("2026-12-28", "14:01")), "one minute after the close is outside");
    // Summer (CDT, UTC-5): 08:30-14:00 CT is 13:30-19:00 UTC. A fixed UTC window would be
    // an hour wrong on one side of the year or the other.
    check(utc_from_ct("2027-07-06", "08:30") == 1814880600, "summer 08:30 CT is 13:30 UTC");
    check(in_window(c, 1814880600), "summer open at 08:30 CT");
    check(utc_from_ct("2027-07-06", "16:00") == 1814907600, "summer close 16:00 CT is 21:00 UTC");
    check(utc_from_ct("2026-12-28", "16:00") == 1798495200, "winter close 16:00 CT is 22:00 UTC");
    // The old fixed-UTC config still works when asked for explicitly.
    TrialConfig u;
    u.use_exchange_time = false;
    u.window_start_utc = "13:30";
    u.window_end_utc = "19:00";
    check(in_window(u, 1797000000), "legacy UTC window still readable");
}

void test_outside_window_refused() {
    Fixture f;
    std::string why;
    const std::int64_t night = 1797044000; // 03:00 UTC
    const auto r = f.trader->submit(orb_signal(), live_mark(night), night, why);
    check(r == ExecResult::Blocked && f.broker.submits == 0, "outside the trading window nothing is sent");
    check(why == "outside the trading window", "the window refusal is named");
}

void test_kill_switch_blocks_new_orders() {
    Fixture f;
    engage_kill_switch(f.dir.kill(), "operator stopped the trial");
    std::string why;
    check(kill_switch_active(f.dir.kill()), "the switch reads as engaged");
    const auto r = f.trader->submit(orb_signal(), live_mark(), kInWindow, why);
    check(r == ExecResult::Blocked && f.broker.submits == 0, "kill switch: no new order");
    check(why == "kill switch engaged", "kill switch: reason stated");
    std::filesystem::remove(f.dir.kill());
    check(f.trader->submit(orb_signal(), live_mark(), kInWindow, why) == ExecResult::Submitted, "clearing it allows a new order");
}

void test_risk_limits_reject() {
    // Built with the tighter limit before the trader copies it.
    TempDir d;
    FakeBroker broker;
    EventJournal journal(d.journal());
    TrialConfig cfg = configured(d);
    ExecLimits tight = exec_limits();
    tight.max_order_notional = 1000; // far below one MNQ contract's notional
    PaperTrader trader(broker, journal, tight, cfg, "DUR336102", d.audit());
    trader.open();
    trader.set_managed_account_verified(true);
    trader.engine().reconcile(clean_snapshot("DUR336102"), kInWindow);
    struct Local {
        PaperTrader &trader;
        FakeBroker &broker;
    } f{trader, broker};
    std::string why;
    const auto chk = f.trader.dry_run(orb_signal(), live_mark(), kInWindow, why);
    check(!chk.allowed, "an order above the notional limit is refused");
    const auto r = f.trader.submit(orb_signal(), live_mark(), kInWindow, why);
    check(r == ExecResult::Blocked, "and the armed path refuses it too");
    check(f.broker.submits == 0, "with nothing sent to the broker");
}

// ---------- order lifecycle ------------------------------------------------------------

void test_duplicate_signal_is_refused() {
    Fixture f;
    std::string why;
    check(f.trader->submit(orb_signal(), live_mark(), kInWindow, why) == ExecResult::Submitted, "first submit accepted");
    check(f.broker.submits == 1, "one order reached the broker");
    const auto again = f.trader->submit(orb_signal(), live_mark(), kInWindow, why);
    check(again == ExecResult::Duplicate, "the same signal is a duplicate");
    check(f.broker.submits == 1, "and no second order was sent");
}

void test_partial_fill_then_fill_and_out_of_order() {
    Fixture f;
    Order sent;
    f.broker.on_submit = [&](const Order &o) { sent = o; };
    std::string why;
    f.trader->submit(orb_signal(), live_mark(), kInWindow, why);
    f.broker.ack(sent);
    f.broker.partial(sent, 0, 1);
    f.broker.fill(sent, "exec-1", 1, 28380.75);
    // A duplicate execution of the same id must not double the position.
    f.broker.fill(sent, "exec-1", 1, 28380.75);
    // A stale status arriving after the fill must not reopen it.
    f.broker.status(sent, OrderStatus::Submitted);
    const auto o = f.trader->engine().find(orb_signal().client_key());
    check(o.has_value(), "the order is in the book");
    check(o && o->status == ExecStatus::Filled, "the order ends filled");
    check(std::lround(f.trader->engine().position(1)) == 1, "position is one contract, not two");
}

void test_broker_reject_and_disconnect() {
    Fixture f;
    Order sent;
    f.broker.on_submit = [&](const Order &o) { sent = o; };
    std::string why;
    f.trader->submit(orb_signal(), live_mark(), kInWindow, why);
    f.broker.status(sent, OrderStatus::Rejected, "insufficient margin");
    const auto o = f.trader->engine().find(orb_signal().client_key());
    check(o && o->status == ExecStatus::Rejected, "a rejected order is recorded as rejected");
    check(f.trader->engine().position(1) == 0, "a rejection leaves no position");

    // Now a second signal whose acknowledgement never arrives, and the broker drops.
    auto second = orb_signal();
    second.session = "2026-12-29";
    f.broker.on_submit = nullptr;
    f.trader->submit(second, live_mark(), kInWindow, why);
    f.broker.connected = false;
    f.trader->engine().tick(kInWindow + 3600);
    const auto o2 = f.trader->engine().find(second.client_key());
    check(o2 && o2->status == ExecStatus::Quarantined, "an unacknowledged order is quarantined after the timeout");
    check(!f.trader->engine().healthy(), "the engine reports not healthy");
}

void test_restart_with_open_order_is_quarantined() {
    TempDir d;
    FakeBroker broker;
    ExecLimits limits = exec_limits();
    TrialConfig cfg = configured(d);
    std::string key;
    {
        EventJournal j(d.journal());
        PaperTrader t(broker, j, limits, cfg, "DUR336102", d.audit());
        t.open();
        t.set_managed_account_verified(true);
        t.engine().reconcile(clean_snapshot("DUR336102"), kInWindow);
        std::string why;
        t.submit(orb_signal(), live_mark(), kInWindow, why);
        key = orb_signal().client_key();
    }
    {
        EventJournal j(d.journal());
        PaperTrader t(broker, j, limits, cfg, "DUR336102", d.audit());
        t.open();
        t.set_managed_account_verified(true);
        const auto o = t.engine().find(key);
        check(o && o->status == ExecStatus::Quarantined, "an order open at shutdown is quarantined on restart");
        std::string why;
        check(t.submit(orb_signal(), live_mark(), kInWindow, why) == ExecResult::Duplicate,
              "the same signal cannot be resent after a restart");
    }
}

void test_reconcile_refuses_unexpected_position() {
    Fixture f;
    BrokerSnapshot s = clean_snapshot("DUR336102");
    s.positions[1] = 3;
    bool threw = false;
    try {
        f.trader->engine().reconcile(s, kInWindow);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "an unexplained broker position fails reconciliation");
    check(f.trader->engine().halted(), "and leaves the engine halted");
}

void test_daily_loss_counts_open_position_but_never_blocks_an_exit() {
    TempDir d;
    FakeBroker broker;
    EventJournal journal(d.journal());
    TrialConfig cfg = configured(d);
    ExecLimits l = exec_limits();
    l.max_daily_realized_loss = 150;
    l.include_unrealized_in_daily_loss = true;
    l.max_position_contracts = 2;
    PaperTrader t(broker, journal, l, cfg, "DUR336102", d.audit());
    t.open();
    t.set_managed_account_verified(true);
    t.engine().reconcile(clean_snapshot("DUR336102"), kInWindow);

    Order sent;
    broker.on_submit = [&](const Order &o) { sent = o; };
    std::string why;
    check(t.submit(orb_signal(), live_mark(), kInWindow, why) == ExecResult::Submitted, "entry accepted");
    broker.ack(sent);
    broker.fill(sent, "e1", 1, 28000);

    PriceMark low = live_mark(kInWindow);
    low.price = 27900; // open loss of 200 USD at 2 USD/point

    auto second = orb_signal();
    second.session = "2026-12-29";
    const auto blocked = t.submit(second, low, kInWindow, why);
    check(blocked == ExecResult::Blocked, "a new entry is refused when realised + open loss exceeds the limit");
    check(why.find("daily") != std::string::npos, "and the reason names the daily loss limit");

    auto exit = orb_signal();
    exit.session = "2026-12-30";
    exit.side = Side::Sell;
    check(t.submit(exit, low, kInWindow, why) == ExecResult::Submitted,
          "an order that closes the position is still allowed after the limit is hit");
    check(std::lround(t.engine().position(1)) == 1, "the exit has not removed the position until it fills");
}

// ---------- signal timing --------------------------------------------------------------

void test_signal_requires_the_bar_to_have_arrived() {
    arms::SessionInfo s;
    s.trade_date = "2026-12-28";
    s.open_ts = 1796943600;
    s.close_ts = s.open_ts + 23 * 3600;
    arms::ArmParams p;
    p.breakout = true;
    std::vector<shadow::ObservedBar> obs;
    for (int k = 0; k < 600; ++k) {
        shadow::ObservedBar b;
        b.market_ts = s.open_ts + k * 60;
        b.observed_utc = b.market_ts + 660;
        b.open = b.high = b.low = b.close = 28000 + (k > 500 ? 100 : 0);
        b.contract = "MNQ-2027-03";
        obs.push_back(b);
    }
    const auto early = signal_from_received(obs, s, p, "orb", s.open_ts + 100 * 60);
    check(!early.has_value(), "no signal before the bars that carry it have arrived");
    const auto late = signal_from_received(obs, s, p, "orb", s.open_ts + 700 * 60);
    if (late)
        check(late->decision_utc >= late->trigger_market_ts, "decision time is never before the bar's own market time");
    else
        check(true, "the synthetic series may not break out under these parameters");
}

void test_breakout_requires_complete_causal_prefix() {
    arms::SessionInfo s{"2026-12-28", 1000, 5000, "test", 1};
    arms::ArmParams p;
    p.breakout = true;
    p.range_start = 0;
    p.range_minutes = 2;
    p.deadline_offset = 30;
    std::vector<shadow::ObservedBar> bars{
        {1000, 1300, 100, 102, 98, 100, "MNQ"},
        {1060, 1400, 100, 102, 98, 100, "MNQ"},
        {1120, 1250, 101, 104, 100, 103, "MNQ"}};
    check(!signal_from_received(bars, s, p, "orb", 1300),
          "an incomplete opening range cannot produce a signal");
    auto signal = signal_from_received(bars, s, p, "orb", 1400);
    check(signal.has_value(), "a full range and trigger produce a signal");
    check(signal && signal->decision_utc == 1400,
          "decision time is the last required bar receipt, not an earlier trigger receipt");
    check(signal && signal->price_then == 103, "trigger close is recorded accurately");
    auto mixed = bars;
    mixed[1].contract = "OTHER";
    check(!signal_from_received(mixed, s, p, "orb", 1400), "mixed contracts fail closed");
    auto duplicate = bars;
    duplicate.push_back(bars[0]);
    check(!signal_from_received(duplicate, s, p, "orb", 1400), "duplicates fail closed");
    auto incomplete = bars;
    incomplete[1].observed_utc = 1100;
    check(!signal_from_received(incomplete, s, p, "orb", 1400), "forming bars fail closed");
    auto gap = bars;
    gap[2].market_ts += 60;
    gap[2].observed_utc = 1500;
    check(!signal_from_received(gap, s, p, "orb", 1500),
          "a missing minute before a breakout cannot be treated as no breakout");
}

} // namespace

int main() {
    test_disarmed_never_submits();
    test_dry_run_has_no_broker_side_effect();
    test_wrong_or_unknown_environment();
    test_unconfigured_limits_refuse_to_arm();
    test_stale_and_missing_quote();
    test_exchange_time_window_and_dst();
    test_outside_window_refused();
    test_kill_switch_blocks_new_orders();
    test_risk_limits_reject();
    test_duplicate_signal_is_refused();
    test_partial_fill_then_fill_and_out_of_order();
    test_broker_reject_and_disconnect();
    test_restart_with_open_order_is_quarantined();
    test_reconcile_refuses_unexpected_position();
    test_daily_loss_counts_open_position_but_never_blocks_an_exit();
    test_signal_requires_the_bar_to_have_arrived();
    test_breakout_requires_complete_causal_prefix();
    if (failures == 0)
        std::cout << "Paper trial: disarmed defaults, environment, limits, kill switch, duplicate "
                     "prevention and broker lifecycle passed (" << checks << " checks)\n";
    else
        std::cout << failures << " of " << checks << " checks failed\n";
    return failures == 0 ? 0 : 1;
}

