// Event-order tests for the arm planner. These are the checks that decide whether an entry
// bar is allowed to use prices printed before its own fill.
#include "Arms.hpp"
#include <cstdlib>
#include <iostream>
#include <string>

using namespace algo::arms;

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

constexpr std::int64_t kOpen = 1000000000; // arbitrary session open
std::int64_t at(int minute) { return kOpen + minute * 60; }

SessionInfo session(int close_minute = 1380, int weekday = 1) {
    SessionInfo s;
    s.trade_date = "2026-11-02";
    s.open_ts = kOpen;
    s.close_ts = kOpen + close_minute * 60;
    s.label = "regular";
    s.weekday = weekday;
    return s;
}

ArmParams monday_params() {
    ArmParams p;
    p.breakout = false;
    p.entry_offset = 990; // 09:30 CT
    p.stop_points = 50;
    p.target_r = 2;
    return p;
}

Bar bar(int minute, double o, double h, double l, double c) {
    return {at(minute), o, h, l, c};
}

void test_entry_bar_cannot_take_the_target() {
    std::vector<Bar> bars{bar(990, 26900, 27050, 26880, 26950),  // entry bar runs past the target
                          bar(1000, 26950, 26960, 26840, 26900)}; // then takes the stop
    const auto leg = plan(bars, session(), monday_params());
    check(leg.traded, "the session trades");
    check(leg.stop == 26850 && leg.target == 27000, "stop 50 below, target 100 above the entry");
    check(leg.exit_reason == "stop", "the entry bar's high does not buy the trade the target");
    check(leg.exit_ts == at(1000), "the exit happens on the later bar");
}

void test_entry_bar_can_take_the_stop() {
    std::vector<Bar> bars{bar(990, 26900, 26910, 26840, 26845)};
    const auto leg = plan(bars, session(), monday_params());
    check(leg.traded && leg.exit_reason == "stop", "a stop inside the entry bar is honoured");
    check(leg.exit_ts == at(990), "and it exits on that same bar");
    check(leg.exit_ref == 26850, "at the stop, not at the bar low");
}

void test_entry_bar_policies_diverge() {
    // Entry bar clears the target but not the stop; the next bar takes the stop.
    std::vector<Bar> bars{bar(990, 26900, 27050, 26880, 27040), bar(1000, 27040, 27045, 26840, 26860)};

    ArmParams stop_only = monday_params();
    stop_only.entry_policy = EntryBarPolicy::StopOnly;
    auto a = plan(bars, session(), stop_only);
    check(a.exit_reason == "stop" && a.exit_ts == at(1000),
          "StopOnly: the entry-bar target is ignored and the later stop binds");

    ArmParams both = monday_params();
    both.entry_policy = EntryBarPolicy::BothSides;
    auto b = plan(bars, session(), both);
    check(b.exit_reason == "target" && b.exit_ts == at(990),
          "BothSides: the entry-bar target is credited immediately");

    ArmParams ignore = monday_params();
    ignore.entry_policy = EntryBarPolicy::IgnoreBoth;
    auto c = plan(bars, session(), ignore);
    check(c.exit_reason == "stop" && c.exit_ts == at(1000),
          "IgnoreBoth: neither side fires on the entry bar, and the later stop still binds");
    check(std::abs(a.exit_ref - c.exit_ref) < 1e-9, "StopOnly and IgnoreBoth agree here");
}

void test_missing_entry_bar_is_a_skip() {
    std::vector<Bar> bars{bar(995, 26900, 26910, 26890, 26900)};
    const auto leg = plan(bars, session(), monday_params());
    check(!leg.traded, "without a bar at the entry instant there is no trade");
    check(leg.skip == "no bar at the entry instant", "the skip names the reason");
}

void test_breakout_entry_and_2r_target() {
    ArmParams p;
    p.breakout = true;
    p.range_start = 930;
    p.range_minutes = 60;
    p.long_only = false;
    std::vector<Bar> bars{bar(930, 26900, 26920, 26880, 26900), bar(960, 26900, 26940, 26860, 26920),
                          bar(989, 26920, 26935, 26890, 26930), bar(1000, 26945, 26960, 26940, 26955),
                          bar(1005, 26955, 27120, 26950, 27110)};
    const auto leg = plan(bars, session(), p);
    check(leg.traded && leg.is_long, "a break above the range goes long");
    check(leg.entry_ref == 26945, "the entry is the bar open when it gapped past the edge");
    check(leg.stop == 26860, "the stop is the opposite edge of the range");
    check(std::abs(leg.target - (26945 + 2 * (26945 - 26860))) < 1e-9, "the target is 2R");
    // The fill is at the target level itself, not at the bar's high: a target is a resting
    // order, and crediting the extreme would assume a perfect fill.
    check(leg.exit_reason == "target" && std::abs(leg.exit_ref - 27115.0) < 1e-9,
          "a later bar fills the target at the target level");
}

void test_both_sides_in_one_bar_is_skipped() {
    ArmParams p;
    p.breakout = true;
    std::vector<Bar> bars{bar(930, 26900, 26920, 26880, 26900), bar(960, 26900, 26940, 26860, 26920),
                          bar(1000, 26900, 26960, 26840, 26900)};
    const auto leg = plan(bars, session(), p);
    check(!leg.traded, "a bar that breaks both edges resolves nothing");
    check(leg.skip.find("both sides") != std::string::npos, "and it is reported as ambiguous");
}

void test_early_close_moves_the_deadline() {
    // 2026-11-26 closes at 12:00 CT = minute 1140; the firm's 15:10 rule would be 1340.
    SessionInfo s = session(1140);
    ArmParams p = monday_params();
    check(deadline_ts(s, p) == at(1139), "the deadline is one minute before an early close");
    // The arm exits at 15:09 CT, one minute inside the firm's 15:10 rule, so the rules
    // layer's own session flatten never has a position to act on.
    check(deadline_ts(session(1380), p) == at(1329), "a regular session exits one minute before 15:10 CT");
    check(deadline_ts(session(1380), p) == at(420 + 909), "15:09 CT is 1329 minutes after the 17:00 open");

    std::vector<Bar> bars{bar(990, 26900, 26910, 26890, 26900), bar(1139, 26900, 26905, 26895, 26900),
                          bar(1145, 26900, 26910, 26000, 26100)}; // after the deadline
    const auto leg = plan(bars, s, p);
    check(leg.traded && leg.exit_reason == "flatten", "an open position is flattened at the deadline");
    check(leg.exit_ts == at(1139), "and not on the bar after the early close");
}

void test_no_trade_after_the_deadline() {
    SessionInfo s = session(1140);
    ArmParams p = monday_params();
    std::vector<Bar> bars{bar(1139, 26900, 26910, 26890, 26900)};
    const auto leg = plan(bars, s, p);
    check(!leg.traded, "an entry instant after the deadline is refused");
}

} // namespace

int main() {
    test_entry_bar_cannot_take_the_target();
    test_entry_bar_can_take_the_stop();
    test_entry_bar_policies_diverge();
    test_missing_entry_bar_is_a_skip();
    test_breakout_entry_and_2r_target();
    test_both_sides_in_one_bar_is_skipped();
    test_early_close_moves_the_deadline();
    test_no_trade_after_the_deadline();
    if (failures) {
        std::cerr << failures << " arm check(s) failed (" << checks << " run)\n";
        return 1;
    }
    std::cout << "Arms: entry-bar ordering, breakouts and deadlines passed (" << checks << " checks)\n";
    return 0;
}
