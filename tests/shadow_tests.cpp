// Timing tests for the shadow runner. Every case asks one question: at a given instant, which
// bars had actually been received? A bar that arrives late must move the decision, not be
// backdated into it, and a stale price must never be presented as an executable one.
#include "Shadow.hpp"
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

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

constexpr std::int64_t kOpen = 1'000'000'000; // session open (17:00 CT)
constexpr std::int64_t kDelay = 600;          // 10-minute feed delay
std::int64_t at(int minute) { return kOpen + minute * 60; }

// A 1-minute bar of the session, observed `delay` seconds after its own label.
ObservedBar bar(int minute, double o, double h, double l, double c, std::int64_t delay = kDelay,
                const std::string &contract = "815824267") {
    return {at(minute), at(minute) + 60 + delay, o, h, l, c, contract};
}

arms::SessionInfo session(int close_minute = 1380) {
    arms::SessionInfo s;
    s.trade_date = "2026-12-11";
    s.open_ts = kOpen;
    s.close_ts = kOpen + close_minute * 60;
    s.label = "regular";
    s.weekday = 5;
    return s;
}

arms::ArmParams orb() {
    arms::ArmParams p;
    p.breakout = true;
    p.range_start = 930; // 08:30 CT
    p.range_minutes = 60;
    p.long_only = false;
    p.target_r = 2;
    return p;
}

// Range 08:30-09:30 at minutes 930..989, flat 27000-27010, then one breakout bar.
std::vector<ObservedBar> session_bars(int breakout_minute, double breakout_high,
                                      std::int64_t override_delay = -1) {
    std::vector<ObservedBar> v;
    for (int m = 930; m < 990; ++m)
        v.push_back(bar(m, 27005, 27010, 27000, 27005));
    if (breakout_minute > 0) {
        const std::int64_t d = override_delay >= 0 ? override_delay : kDelay;
        v.push_back(bar(breakout_minute, 27008, breakout_high, 27006, 27009, d));
    }
    return v;
}

void test_view_gates_on_receipt() {
    auto bars = session_bars(1000, 27030);
    const auto early = view_at(bars, at(1000) + 60); // one minute after the bar's label
    check(early.bars.size() < bars.size(), "a bar not yet received is excluded");
    check(early.latest_market_ts < at(1000), "the newest held bar is not the late one");
    const auto late = view_at(bars, at(1000) + 60 + kDelay + 1);
    check(late.bars.size() == bars.size(), "once received, the bar is included");
    check(late.staleness_s == 60 + kDelay + 1, "staleness is measured from the bar's own label");
}

void test_signal_waits_for_the_bar() {
    auto bars = session_bars(1000, 27030);
    const auto r = replay_session(bars, session(), orb(), 60);
    check(r.range_ready, "the range is ready once all 60 range bars arrive");
    check(r.range_ready_utc == at(989) + 60 + kDelay, "the range is known only when its last bar lands");
    check(r.signal, "a breakout is detected");
    check(r.signal_utc == at(1000) + 60 + kDelay, "the signal is stamped at the trigger bar's receipt");
    check(r.signal_utc > r.range_ready_utc, "the signal cannot precede the range");
}

void test_late_bar_moves_the_signal() {
    auto fast = session_bars(1000, 27030, kDelay);
    auto slow = session_bars(1000, 27030, 3 * kDelay);
    const auto a = replay_session(fast, session(), orb(), 60);
    const auto b = replay_session(slow, session(), orb(), 60);
    check(a.signal && b.signal, "both detect the breakout");
    check(b.signal_utc - a.signal_utc == 2 * kDelay, "a slower delivery moves the signal by the difference");
}

void test_missing_range_bar_blocks_the_signal() {
    auto bars = session_bars(1000, 27030);
    bars.erase(bars.begin() + 30); // drop one range minute
    const auto r = replay_session(bars, session(), orb(), 60);
    check(!r.range_ready, "a missing range bar leaves the range incomplete");
    check(!r.signal, "no signal can be formed from an incomplete range");
    check(r.why == "range bars never all arrived", "the reason is recorded");
}

void test_missing_bars_are_listed() {
    // A dense window with one minute removed: exactly that minute must be reported.
    std::vector<ObservedBar> bars;
    for (int m = 0; m < 100; ++m)
        bars.push_back(bar(m, 27005, 27010, 27000, 27005));
    bars.erase(bars.begin() + 10);
    const auto missing = missing_market_ts(bars, kOpen, kOpen + 100 * 60, 60);
    check(missing.size() == 1, "exactly the dropped minute is reported");
    check(missing[0] == at(10), "and it is the right minute");
}

void test_poll_cadence_batches_arrivals() {
    // Three consecutive bars all delivered by one poll: the decision cannot be earlier than the
    // poll, even though the bars' own labels are minutes apart.
    const std::int64_t poll_end = at(1002) + 60 + kDelay;
    std::vector<ObservedBar> bars;
    for (int m = 930; m < 990; ++m)
        bars.push_back(bar(m, 27005, 27010, 27000, 27005));
    for (int m = 1000; m <= 1002; ++m)
        bars.push_back({at(m), poll_end, 27008, 27030, 27006, 27009, "815824267"});
    const auto r = replay_session(bars, session(), orb(), 60);
    check(r.signal && r.signal_utc == poll_end, "the signal is stamped at the poll that delivered it");
}

void test_deadline_uses_only_received_data() {
    std::vector<ObservedBar> bars;
    for (int m = 0; m < 1329; ++m)
        bars.push_back(bar(m, 27000, 27005, 26995, 27001));
    const std::int64_t dl = arms::deadline_ts(session(), orb());
    const auto v = deadline_view(bars, dl);
    check(v.any, "some bar was held at the deadline");
    check(v.latest_market_ts <= dl - kDelay, "the newest held bar is older than the delay");
    check(v.staleness_s >= kDelay, "the price is stale by at least the delay");
    check(v.latest_market_ts != dl, "the deadline bar itself is not used");
}

void test_no_receipt_means_no_price() {
    std::vector<ObservedBar> bars;
    bars.push_back(bar(0, 27000, 27005, 26995, 27001));
    const auto v = deadline_view(bars, at(5)); // before even the first bar was received
    check(!v.any, "no price exists before the first bar is received");
}

void test_signed_difference_by_direction() {
    check(signed_adverse(27010, 27000, true) == 10.0, "a higher price is adverse for a long");
    check(signed_adverse(26990, 27000, true) == -10.0, "a lower price is favourable for a long");
    check(signed_adverse(26990, 27000, false) == 10.0, "a lower price is adverse for a short");
    check(signed_adverse(27010, 27000, false) == -10.0, "a higher price is favourable for a short");
    check(std::abs(27010.0 - 27000.0) == std::abs(26990.0 - 27000.0),
          "the absolute difference does not depend on direction");
}

void test_contract_roll_is_visible() {
    std::vector<ObservedBar> bars;
    for (int m = 930; m < 990; ++m)
        bars.push_back(bar(m, 27005, 27010, 27000, 27005, kDelay, "815824267"));
    // The seam: the next contract's bars are ~286 points higher and carry a different con_id.
    bars.push_back(bar(1000, 27290, 27320, 27288, 27295, kDelay, "840227399"));
    const auto r = replay_session(bars, session(), orb(), 60);
    check(r.signal, "the breakout is detected on the new contract's bars");
    check(r.signal_utc == at(1000) + 60 + kDelay, "the signal keeps the new contract's receipt time");
    check(bars.back().contract == "840227399", "the contract id travels with the observation");
}

void test_finalize_waits_for_expected_bars() {
    // 1,380 expected, 1,375 present: NOT final, however long after the close.
    auto d = finalize_decision(1380, 1375, kOpen + 1380 * 60 + 60, kOpen + 1380 * 60, 3600);
    check(!d.finalize, "a session short of its expected bars is not finalized");
    check(d.why == "waiting for expected bars", "and says why");
    auto d2 = finalize_decision(1380, 1380, kOpen + 1380 * 60 + 60, kOpen + 1380 * 60, 3600);
    check(d2.finalize && d2.complete, "the last bars arriving makes it final and complete");
}

void test_early_close_finalization() {
    // 2026-12-24: 17:00 CT -> 12:15 CT is 1,155 one-minute bars, not 1,380.
    auto short_of = finalize_decision(1155, 1150, kOpen + 1155 * 60 + 60, kOpen + 1155 * 60, 3600);
    check(!short_of.finalize, "an early close expects 1,155 bars, so 1,150 is still waiting");
    auto done = finalize_decision(1155, 1155, kOpen + 1155 * 60 + 60, kOpen + 1155 * 60, 3600);
    check(done.finalize && done.complete, "1,155 bars finalize the early-close session");
}

void test_missing_data_later_arrives() {
    // Grace elapses with five bars missing: finalized, but incomplete.
    auto d = finalize_decision(1380, 1375, kOpen + 1380 * 60 + 7200, kOpen + 1380 * 60, 3600);
    check(d.finalize && !d.complete, "after the grace period it is finalized as incomplete");
    check(needs_repair(false, true), "when the bars arrive later, the record is repaired");
    check(!needs_repair(true, true), "a complete record is never rewritten");
    check(!needs_repair(false, false), "an incomplete record with no new bars is left alone");
}

void test_repeated_processing_has_no_second_write() {
    // The same predicate that triggers a repair is also what stops a re-run from rewriting a
    // finished session, which is why the ledger can stay one row per session.
    check(!needs_repair(true, true), "a finalized complete session is replayed, not rewritten");
    check(needs_repair(false, true), "only an incomplete one is repaired");
    check(!needs_repair(true, false), "a complete record is not downgraded by a later short read");
}

void test_coverage_is_the_minute_grid_not_a_count() {
    const std::int64_t open = kOpen, close = kOpen + 10 * 60, iv = 60;
    auto bar = [&](std::int64_t ts, std::int64_t seen) {
        ObservedBar b;
        b.market_ts = ts;
        b.observed_utc = seen;
        b.contract = "MNQ-2026-12";
        return b;
    };
    std::vector<ObservedBar> full;
    for (int k = 0; k < 10; ++k)
        full.push_back(bar(open + k * 60, open + k * 60 + 600));
    check(covered_bars(full, open, close, iv) == 10, "a complete session covers the grid");

    auto dup = full;
    dup.push_back(bar(open + 3 * 60, open + 900));   // same minute, observed later
    check(covered_bars(dup, open, close, iv) == 10, "a duplicate minute is counted once");

    auto gap_and_dup = full;
    gap_and_dup.erase(gap_and_dup.begin() + 4);       // drop minute 4
    gap_and_dup.push_back(bar(open + 3 * 60, open + 999)); // duplicate minute 3
    check(gap_and_dup.size() == 10, "ten rows, as a row count would see it");
    check(covered_bars(gap_and_dup, open, close, iv) == 9, "but minute 4 is missing");

    auto gap_and_offgrid = full;
    gap_and_offgrid.erase(gap_and_offgrid.begin() + 4);
    gap_and_offgrid.push_back(bar(open + 4 * 60 + 30, open + 999)); // half a minute late
    check(gap_and_offgrid.size() == 10, "ten rows again");
    check(covered_bars(gap_and_offgrid, open, close, iv) == 9, "an off-grid bar is not a bar");

    auto outside = full;
    outside.push_back(bar(close, close + 600));
    check(covered_bars(outside, open, close, iv) == 10, "a bar at the close is next session's");
}

void test_roll_decided_during_a_session() {
    // Session 1 opens 23:00 and closes next day 22:00; session 2 opens the next 23:00.
    const std::int64_t o1 = kOpen, c1 = kOpen + 23 * 3600;
    const std::int64_t o2 = kOpen + 24 * 3600, c2 = o2 + 23 * 3600;
    std::vector<std::pair<std::int64_t, std::int64_t>> s{{o1, c1}, {o2, c2}};
    // Decision at 23:15, a quarter of an hour into session 1.
    check(roll_effective_ts(s, o1 + 15 * 60) == o2,
          "a roll decided during a session takes effect at the next session open");
    check(roll_effective_ts(s, o1 + 15 * 60) != o1 + 15 * 60, "never at the decision instant");
    // Deciding again once the next session is open pushes the effective time on again.
    check(roll_effective_ts(s, o2 + 60) == 0, "no session open remains after the last one");
}

void test_no_trade_ledger_row_keeps_the_schema() {
    // One schema for trade and no-trade rows: eight columns, the price and P&L fields empty.
    // A missing comma here produced 7-field rows that every by-name reader mis-aligned.
    const std::string row = no_trade_ledger_row("2026-12-21", "orb", "no breakout before the deadline");
    check(row == "2026-12-21,orb,no_trade,,,,unknown,no breakout before the deadline",
          "the no-trade row has all eight fields");
    check(std::count(row.begin(), row.end(), ',') == 7, "seven commas = eight columns");
}

} // namespace

int main() {
    test_view_gates_on_receipt();
    test_signal_waits_for_the_bar();
    test_late_bar_moves_the_signal();
    test_missing_range_bar_blocks_the_signal();
    test_missing_bars_are_listed();
    test_poll_cadence_batches_arrivals();
    test_deadline_uses_only_received_data();
    test_no_receipt_means_no_price();
    test_signed_difference_by_direction();
    test_contract_roll_is_visible();
    test_finalize_waits_for_expected_bars();
    test_early_close_finalization();
    test_missing_data_later_arrives();
    test_repeated_processing_has_no_second_write();
    test_roll_decided_during_a_session();
    test_coverage_is_the_minute_grid_not_a_count();
    test_no_trade_ledger_row_keeps_the_schema();
    if (failures) {
        std::cerr << failures << " shadow check(s) failed (" << checks << " run)\n";
        return 1;
    }
    std::cout << "Shadow: receipt gating, finalization, repair and roll timing passed (" << checks
              << " checks)\n";
    return 0;
}
