// Timing tests for the shadow runner: when a signal is knowable and which bar price exists
// before the deadline. A bar's close does not exist until its interval ends, and a live
// process only sees it after the feed's delay, so both must be explicit.
#include "Shadow.hpp"
#include <cstdlib>
#include <iostream>
#include <string>

using namespace algo;
using namespace algo::shadow;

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

constexpr std::int64_t kOpen = 1'000'000'000;

std::vector<arms::Bar> minute_bars(int n, std::int64_t step = 60) {
    std::vector<arms::Bar> v;
    for (int i = 0; i < n; ++i) {
        const double px = 27000.0 + i;
        v.push_back({kOpen + i * step, px, px + 5, px - 5, px + 1});
    }
    return v;
}

void test_interval_inference() {
    auto one = minute_bars(10);
    check(infer_interval_s(one) == 60, "1-minute bars infer a 60s interval");
    auto five = minute_bars(10, 300);
    check(infer_interval_s(five) == 300, "5-minute bars infer a 300s interval");
}

void test_decision_instant_includes_delay() {
    auto bars = minute_bars(5);
    arms::Leg leg;
    leg.traded = true;
    leg.entry_ts = bars[3].ts;
    leg.entry_ref = bars[3].open;
    leg.is_long = true;
    const auto s0 = evaluate(bars, leg, 60, 0);
    check(s0.ok, "a traded leg produces a signal");
    check(s0.bar_end_ts == leg.entry_ts + 60, "bar end is one interval after the bar's start");
    check(s0.decision_ts == s0.bar_end_ts, "zero delay means the signal is knowable at bar end");
    check(s0.decision_price == bars[3].close, "the decision price is the trigger bar's close");
    const auto s600 = evaluate(bars, leg, 60, 600);
    check(s600.decision_ts == s0.decision_ts + 600, "a 600s feed delay moves the signal 10 minutes");
}

void test_untraded_leg_has_no_signal() {
    auto bars = minute_bars(3);
    arms::Leg leg;
    leg.traded = false;
    leg.skip = "no breakout before the deadline";
    const auto s = evaluate(bars, leg, 60, 600);
    check(!s.ok, "an untraded leg produces no signal");
    check(s.why == "no breakout before the deadline", "the skip reason is carried through");
}

void test_deadline_bar_choice() {
    // A 1-minute session whose last bar starts exactly at the deadline: its close is only
    // knowable at deadline + 60, so the last EXECUTABLE price is the previous bar.
    auto bars = minute_bars(10);
    const std::int64_t dl = bars[9].ts;
    const auto *executed = last_bar_complete_by(bars, dl, 60);
    const auto *modelled = last_bar_started_by(bars, dl);
    check(modelled != nullptr && modelled->ts == bars[9].ts,
          "the backtest flattens on the bar starting at the deadline");
    check(executed != nullptr && executed->ts == bars[8].ts,
          "the executable price is the previous bar's close");
    check(flatten_price_lag_s(modelled->ts, 60, dl) == 60,
          "the modelled flatten price is knowable 60s after the deadline");
    check(flatten_price_lag_s(executed->ts, 60, dl) == 0,
          "the executable bar's price exists exactly at the deadline");
}

void test_five_minute_flatten_is_later() {
    auto bars = minute_bars(10, 300);
    const std::int64_t dl = bars[9].ts;
    const auto *modelled = last_bar_started_by(bars, dl);
    check(modelled->ts == bars[9].ts, "5-minute flatten uses the bar starting at the deadline");
    check(flatten_price_lag_s(modelled->ts, 300, dl) == 300,
          "that price is knowable five minutes after the deadline");
}

void test_adverse_side_sign() {
    check(adverse_side(27010.0, 27000.0, true) == 10.0, "a higher entry is adverse for a long");
    check(adverse_side(26990.0, 27000.0, true) == -10.0, "a lower entry is favourable for a long");
    check(adverse_side(26990.0, 27000.0, false) == 10.0, "a lower entry is adverse for a short");
}

} // namespace

int main() {
    test_interval_inference();
    test_decision_instant_includes_delay();
    test_untraded_leg_has_no_signal();
    test_deadline_bar_choice();
    test_five_minute_flatten_is_later();
    test_adverse_side_sign();
    if (failures) {
        std::cerr << failures << " shadow check(s) failed (" << checks << " run)\n";
        return 1;
    }
    std::cout << "Shadow: signal timing and deadline-bar choice passed (" << checks << " checks)\n";
    return 0;
}
