// Deterministic prop-firm rules tests. No broker, no network, no orders: the simulator is
// fed synthetic bars and fills by hand so every assertion is arithmetic.
#include "PropFirm.hpp"
#include <cmath>
#include <iostream>
#include <string>

using namespace algo::prop;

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

// 2026-12-01T00:00:00Z == 2026-11-30 18:00 CT (CST, -360). Minute 0 is 18:00 local, which is
// inside the 17:00 -> 15:10 trading day and before the 15:08 cutoff.
constexpr std::int64_t kBase = 1796083200;
std::int64_t at(double minutes) { return kBase + static_cast<std::int64_t>(minutes * 60); }
constexpr double kDayTwo = 23 * 60; // next 17:00 local

Rules mnq_rules() {
    Rules r;
    r.name = "test-mnq";
    r.starting_balance = 50000;
    r.profit_target = 3000;
    r.max_loss_limit = 2000;
    r.consistency = ConsistencyMode::Off;
    r.min_trading_days = 1;
    r.max_contracts_mini = 5;
    r.micro_per_mini = 10;
    r.instrument_is_micro = true; // 50 MNQ
    r.tick_size = 0.25;
    r.tick_value = 0.50; // 1 point = $2 per contract
    r.commission_per_contract_side = 0.62;
    r.exchange_fee_per_contract_side = 0.37;
    return r;
}

void test_unrealised_breach_then_recovery() {
    Simulator sim(mnq_rules(), at(0));
    sim.fill(at(1), true, 40, 20000);
    sim.mark(at(2), 19975); // 40 x -25 x 2 = -$2,000
    check(sim.status().failed, "unrealised loss at the limit fails the account");
    check(sim.status().position == 0, "breach forces the position flat");
    check(sim.status().verdict.find("maximum loss") != std::string::npos,
          "verdict names the maximum loss limit");
    sim.mark(at(3), 20010); // market recovers afterwards
    check(sim.status().failed, "a recovery after the breach does not un-fail the account");
    bool breach = false, fail = false;
    for (const auto &e : sim.events()) {
        breach = breach || e.kind == "breach";
        fail = fail || e.kind == "fail";
    }
    check(breach && fail, "breach and fail are both in the event log");
    bool rejected = false;
    sim.fill(at(4), true, 1, 20000);
    for (const auto &e : sim.events())
        rejected = rejected || e.kind == "reject";
    check(rejected, "no new trade is accepted after the verdict");
}

void test_intrabar_order_is_conservative() {
    Simulator sim(mnq_rules(), at(0));
    sim.fill(at(1), true, 40, 20000);
    // A bar whose high came first in reality is still judged on its low first: bar data
    // cannot order the two, so the adverse extreme is assumed to print first.
    sim.extremes(at(2), 20050, 19975);
    check(sim.status().failed, "adverse intrabar extreme is applied first");
}

void test_eod_trailing_uses_close_not_intraday_peak() {
    Rules r = mnq_rules();
    r.mll_mode = MllMode::TrailingEod;
    Simulator sim(r, at(0));
    sim.fill(at(1), true, 10, 20000);
    sim.mark(at(2), 20150); // +$3,000 open, not a close
    check(std::abs(sim.status().mll - 48000.0) < 1e-9, "intraday equity does not move an EOD threshold");
    sim.mark(at(3), 20010);
    sim.finish(at(4)); // +$200 day
    // +$200 gross on 10 MNQ, less $19.80 of round-trip fees.
    check(std::abs(sim.status().mll - 48180.2) < 1e-6,
          "end-of-day balance moves the threshold (mll=" + std::to_string(sim.status().mll) + ")");
    sim.fill(at(kDayTwo + 1), false, 10, 19990); // -$200
    sim.finish(at(kDayTwo + 5));
    check(std::abs(sim.status().mll - 48180.2) < 1e-6, "threshold never moves down");
}

void test_intraday_trailing_locks_at_start() {
    Rules r = mnq_rules();
    r.mll_mode = MllMode::TrailingIntraday;
    Simulator sim(r, at(0));
    sim.fill(at(1), true, 10, 20000);
    sim.mark(at(2), 20150); // +$3,000 open
    check(std::abs(sim.status().mll - 50000.0) < 1e-6,
          "intraday trail locks at the starting balance, not above it");
}

void test_static_threshold_never_moves() {
    Rules r = mnq_rules();
    r.mll_mode = MllMode::Static;
    Simulator sim(r, at(0));
    sim.fill(at(1), true, 10, 20000);
    sim.mark(at(2), 20200);
    sim.finish(at(3));
    check(std::abs(sim.status().mll - 48000.0) < 1e-9, "a static threshold stays put");
}

void test_contract_limit() {
    Simulator sim(mnq_rules(), at(0));
    sim.fill(at(1), true, 60, 20000); // 6 minis against a 5-mini cap
    check(sim.status().position == 0, "an over-size order is refused");
    check(sim.contracts_remaining() == 50, "the cap is expressed in the traded unit (50 micros)");
    sim.fill(at(2), true, 50, 20000);
    check(sim.status().position == 50, "the cap itself is allowed");
    check(sim.contracts_remaining() == 0, "no room left after the cap");
}

void test_session_cutoff_and_forced_flatten() {
    Simulator sim(mnq_rules(), at(0));
    const double to_close = (1440 - 1080) + 905; // 15:05 local next day
    sim.fill(at(to_close), true, 1, 20000);
    check(sim.status().position == 1, "a fill before the cutoff is accepted");
    sim.mark(at(to_close + 7), 20001); // 15:12 local, past the 15:10 close
    check(sim.status().position == 0, "an open position is flattened at the session close");
    bool flat = false;
    for (const auto &e : sim.events())
        flat = flat || e.kind == "flatten";
    check(flat, "the forced flat is logged");
    check(!sim.can_trade(at(to_close + 7)), "no new entry after the cutoff");
    check(sim.can_trade(at(kDayTwo)), "entries resume at the next session open");
}

void test_exit_is_never_blocked_by_the_entry_cutoff() {
    Simulator sim(mnq_rules(), at(0));
    const double cutoff = (1440 - 1080) + 909; // 15:09 local, past the 15:08 entry cutoff
    sim.fill(at(cutoff - 4), true, 1, 20000);
    check(sim.status().position == 1, "entry before the cutoff is accepted");
    sim.fill(at(cutoff), false, 1, 20010);
    check(sim.status().position == 0, "an exit after the entry cutoff is still accepted");
    sim.fill(at(cutoff), true, 1, 20000);
    check(sim.status().position == 0, "a new entry after the cutoff is refused");
}

void test_forced_liquidation_books_the_extreme_and_its_fee() {
    Simulator sim(mnq_rules(), at(0));
    sim.fill(at(1), true, 40, 20000);          // 40 x $0.99 entry fee
    sim.extremes(at(2), 20050.0, 19974.0);     // adverse extreme first, then a better close
    sim.mark(at(2), 20020.0);
    const auto st = sim.status();
    check(st.failed, "an intrabar dip through the threshold liquidates");
    // The fill is at the adverse extreme (19,974), so the loss overshoots the threshold by 80
    // rather than stopping neatly at it -- and both sides' fees are charged.
    check(std::abs(st.balance - (50000.0 - 40 * 0.99 - 40 * 26.0 * 2.0 - 40 * 0.99)) < 1e-6,
          "the liquidation fills at the extreme and charges the closing fee (balance=" +
              std::to_string(st.balance) + ")");
    check(std::abs(st.realised - (-2080.0 - 2 * 40 * 0.99)) < 1e-6,
          "realised P&L carries both sides' fees");
    bool flatten_at_extreme = false;
    for (const auto &e : sim.events())
        if (e.kind == "flatten" && e.detail.find("19974") != std::string::npos)
            flatten_at_extreme = true;
    check(flatten_at_extreme, "the forced fill is at the adverse extreme, not the recovering close");
}

void test_daily_loss_limit_is_not_a_breach() {
    Rules r = mnq_rules();
    r.daily_loss_limit = 500;
    Simulator sim(r, at(0));
    sim.fill(at(1), true, 10, 20000);
    sim.mark(at(2), 19970); // -$600
    check(!sim.status().failed, "a daily loss limit is not a rule failure");
    check(sim.status().day_locked, "the day is locked");
    check(sim.status().position == 0, "positions are flattened at the daily limit");
    sim.fill(at(3), true, 1, 20000);
    check(sim.status().position == 0, "no new entries while the day is locked");
}

void test_stop_fills_worse_than_trigger() {
    Simulator sim(mnq_rules(), at(0));
    sim.fill(at(1), true, 1, 20000);
    // Stop trigger was 19975; the fill is two ticks worse. The simulator books what it is
    // given, so the slippage shows up in realised P&L rather than being smoothed away.
    sim.fill(at(2), false, 1, 19974);
    const double expected = (19974.0 - 20000.0) * 2.0 - 2 * (0.62 + 0.37);
    check(std::abs(sim.status().realised - expected) < 1e-6,
          "realised P&L includes the worse fill and both fees (" +
              std::to_string(sim.status().realised) + ")");
}

void test_consistency_raises_the_target() {
    Rules r = mnq_rules();
    r.consistency = ConsistencyMode::PercentOfProfitTarget;
    r.consistency_threshold = 0.55;
    Simulator sim(r, at(0));
    sim.fill(at(1), true, 1, 20000);
    sim.fill(at(2), false, 1, 21100); // +$2,200 gross
    sim.finish(at(3));
    check(sim.effective_target() > 3900,
          "a big best day lifts the target (target=" + std::to_string(sim.effective_target()) + ")");
    check(!sim.status().passed, "the original target alone no longer passes");
}

void test_minimum_trading_days() {
    Rules r = mnq_rules();
    r.min_trading_days = 2;
    Simulator sim(r, at(0));
    sim.fill(at(1), true, 1, 20000);
    sim.fill(at(2), false, 1, 21502); // +$3,004 gross
    sim.finish(at(3));
    check(!sim.status().passed, "hitting the target on day one is not a pass");
    check(sim.status().trading_days == 1, "day one is counted");
    sim.fill(at(kDayTwo + 1), true, 1, 20000);
    sim.fill(at(kDayTwo + 2), false, 1, 20050);
    sim.finish(at(kDayTwo + 3));
    check(sim.status().passed, "the target plus the minimum days passes");
    check(sim.status().verdict.find("funded phase") != std::string::npos,
          "the pass verdict says the funded phase is separate");
}

void test_research_mode_continues_after_a_breach() {
    Rules r = mnq_rules();
    r.min_trading_days = 5; // no pass can intervene
    r.stop_at_verdict = false;
    Simulator sim(r, at(0));
    sim.fill(at(1), true, 40, 20000);
    sim.mark(at(2), 19975); // equity at the limit: breach
    check(sim.status().failed, "the breach is still recorded in research mode");
    check(sim.status().position == 40,
          "and research mode does not liquidate on a hypothetical breach");
    const auto events_before = sim.events().size();
    sim.mark(at(3), 19990);
    int breaches = 0;
    for (const auto &e : sim.events())
        breaches += (e.kind == "breach");
    check(breaches == 1, "the breach is recorded once, not on every later mark");
    sim.fill(at(4), false, 40, 19990);
    check(sim.status().position == 0, "the strategy's own exit still closes the position");
    check(sim.events().size() > events_before, "and the later activity is logged");
}

void test_trading_can_continue_after_a_verdict() {
    Rules r = mnq_rules();
    r.min_trading_days = 1;
    r.stop_at_verdict = false;
    Simulator sim(r, at(0));
    sim.fill(at(1), true, 1, 20000);
    sim.fill(at(2), false, 1, 21502); // +$3,004: target reached
    sim.finish(at(3));
    check(sim.status().passed, "the evaluation is still recorded as passed");
    sim.fill(at(kDayTwo + 1), true, 1, 20000);
    check(sim.status().position == 1,
          "with stop_at_verdict off the sample keeps trading after the pass");
}

void test_fees_are_charged_per_side() {
    Simulator sim(mnq_rules(), at(0));
    sim.fill(at(1), true, 5, 20000);
    sim.fill(at(2), false, 5, 20000);
    const double expected = -2 * 5 * (0.62 + 0.37);
    check(std::abs(sim.status().realised - expected) < 1e-6,
          "round trip pays commission and exchange fees both sides");
    check(std::abs(sim.status().balance - (50000 + expected)) < 1e-6, "fees leave the balance");
}

void test_funded_phase_is_separate() {
    FundedRules r;
    r.payout_cap = 2000;
    r.winning_days_required = 5;
    r.min_winning_day = 150;
    r.profit_split = 0.90;
    FundedAccount acct(r, 6000);
    for (int i = 0; i < 4; ++i)
        acct.on_day(200);
    check(!acct.status().payout_eligible, "four winning days are not enough");
    acct.on_day(100); // below the $150 minimum
    check(!acct.status().payout_eligible, "a small day does not count");
    acct.on_day(200);
    const auto s = acct.status();
    check(s.payout_eligible, "five winning days make a payout eligible");
    check(std::abs(s.max_payout - 2000.0) < 1e-9, "payout is capped for a 50K XFA");
    check(std::abs(s.trader_share - 1800.0) < 1e-9, "90/10 split");
}

} // namespace

int main() {
    test_unrealised_breach_then_recovery();
    test_intrabar_order_is_conservative();
    test_eod_trailing_uses_close_not_intraday_peak();
    test_intraday_trailing_locks_at_start();
    test_static_threshold_never_moves();
    test_contract_limit();
    test_session_cutoff_and_forced_flatten();
    test_exit_is_never_blocked_by_the_entry_cutoff();
    test_forced_liquidation_books_the_extreme_and_its_fee();
    test_daily_loss_limit_is_not_a_breach();
    test_stop_fills_worse_than_trigger();
    test_consistency_raises_the_target();
    test_minimum_trading_days();
    test_research_mode_continues_after_a_breach();
    test_trading_can_continue_after_a_verdict();
    test_fees_are_charged_per_side();
    test_funded_phase_is_separate();
    if (failures) {
        std::cerr << failures << " prop-firm check(s) failed (" << checks << " run)\n";
        return 1;
    }
    std::cout << "Prop-firm rules: thresholds, sessions, contracts, costs and payouts passed ("
              << checks << " checks)\n";
    return 0;
}
