#include "CrtClock.hpp"
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {
int failures = 0;

void check(bool ok, const std::string &what) {
    if (!ok) {
        std::fprintf(stderr, "FAILED: %s\n", what.c_str());
        ++failures;
    }
}
void near(double a, double b, const std::string &what, double tol = 1e-6) {
    check(std::abs(a - b) <= tol,
          what + " (got " + std::to_string(a) + ", want " + std::to_string(b) + ")");
}

algo::Bar mk(const std::string &ts, double o, double h, double l, double c) {
    algo::Bar b;
    b.date = ts;
    b.ticker = 1;
    b.open = o;
    b.high = h;
    b.low = l;
    b.close = c;
    return b;
}

std::string stamp(const char *date, int hour, int minute) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%sT%02d:%02d:00Z", date, hour, minute);
    return buf;
}

void add_bucket(std::vector<algo::Bar> &out, const char *date, int start_hour, int start_minute,
                double o, double h, double l, double c, int bars = 16) {
    int hour = start_hour, minute = start_minute;
    for (int i = 0; i < bars; ++i) {
        out.push_back(mk(stamp(date, hour, minute), o, h, l, c));
        minute += 15;
        while (minute >= 60) {
            minute -= 60;
            ++hour;
        }
    }
}

algo::CrtClockConfig cfg() {
    algo::CrtClockConfig c;
    c.buckets = {{570, 240}, {810, 240}}; // 09:30-13:30, 13:30-17:30 ET
    c.multiplier = 100;
    c.tick_size = 0.1;
    c.quantity = 1;
    c.fee = 2.5;
    c.slippage_bps = 0;
    c.max_hold_hours = 8;
    return c;
}

// 2026-01-05 EST: 09:30 ET = 14:30Z, 13:30 ET = 18:30Z.
std::vector<algo::Bar> bullish_fixture() {
    std::vector<algo::Bar> b;
    add_bucket(b, "2026-01-05", 14, 30, 105, 110, 100, 106);
    add_bucket(b, "2026-01-05", 18, 30, 104, 106, 101, 103, 15);
    b.push_back(mk(stamp("2026-01-05", 22, 15), 103, 106, 95, 105)); // sweep low, close inside
    b.push_back(mk(stamp("2026-01-05", 22, 30), 104, 105, 103, 104)); // exact entry bar
    b.push_back(mk(stamp("2026-01-05", 22, 45), 105, 111, 104, 110));
    return b;
}

// --- timezone ---------------------------------------------------------------------
void test_timezone_instants() {
    struct Case {
        const char *utc, *date;
        int minute;
    };
    // Ground truth from the IANA database (America/New_York).
    const Case cases[] = {
        {"2026-03-08T06:59:59Z", "2026-03-08", 1 * 60 + 59},   // last minute of EST
        {"2026-03-08T07:00:00Z", "2026-03-08", 3 * 60 + 0},    // DST begins, clock jumps
        {"2026-11-01T05:59:59Z", "2026-11-01", 1 * 60 + 59},   // last minute of EDT
        {"2026-11-01T06:00:00Z", "2026-11-01", 1 * 60 + 0},    // DST ends, clock repeats
        {"2026-01-06T03:00:00Z", "2026-01-05", 22 * 60 + 0},   // crosses midnight backwards
        {"2026-07-04T03:59:00Z", "2026-07-03", 23 * 60 + 59},  // previous local day
    };
    for (const auto &c : cases) {
        std::string date;
        int minute = -1;
        const bool ok = algo::et_local_from_utc(c.utc, date, minute);
        check(ok, std::string("conversion works for ") + c.utc);
        check(date == c.date, std::string(c.utc) + " date " + date + " want " + c.date);
        check(minute == c.minute,
              std::string(c.utc) + " minute " + std::to_string(minute) + " want " +
                  std::to_string(c.minute));
    }
}

// --- candle construction -----------------------------------------------------------
void test_duplicate_off_grid_and_missing() {
    auto b = bullish_fixture();
    // duplicate timestamp
    b.insert(b.begin() + 3, b[3]);
    // off-grid timestamp inside a bucket
    b.insert(b.begin() + 6, mk(stamp("2026-01-05", 15, 7), 105, 110, 100, 106));
    const auto r = algo::run_crt_clock(b, cfg());
    check(r.duplicate_bars == 1, "one duplicate timestamp counted");
    check(r.off_grid_bars == 1, "one off-grid timestamp counted");
}

void test_missing_bar_makes_candle_incomplete() {
    auto b = bullish_fixture();
    b.erase(b.begin() + 5); // drop one range-candle bar
    const auto r = algo::run_crt_clock(b, cfg());
    bool saw_incomplete = false;
    for (const auto &c : r.candles)
        if (!c.complete && c.session_date == "2026-01-05" && c.start_minute == 570)
            saw_incomplete = true;
    check(saw_incomplete, "missing bar makes the range candle incomplete");
    check(r.trades.empty(), "no trade without a complete range candle");
}

void test_missing_full_session_does_not_pair() {
    std::vector<algo::Bar> b;
    add_bucket(b, "2026-01-05", 14, 30, 105, 110, 100, 106);
    // 2026-01-05 13:30 bucket and the whole of 2026-01-06 are absent.
    add_bucket(b, "2026-01-07", 14, 30, 106, 111, 101, 107);
    add_bucket(b, "2026-01-07", 18, 30, 107, 108, 105, 106);
    b.push_back(mk(stamp("2026-01-07", 22, 30), 106, 107, 105, 106));
    const auto r = algo::run_crt_clock(b, cfg());
    check(r.pairs_examined == 1, "only the in-session pair is examined");
    for (const auto &t : r.trades)
        check(t.range_start >= "2026-01-07", "no pair spans the missing session");
    check(r.trades.empty(), "the in-session pair produced no trade");
}

// --- signals -----------------------------------------------------------------------
void test_cross_session_pair_rejected() {
    std::vector<algo::Bar> b;
    add_bucket(b, "2026-01-05", 18, 30, 105, 110, 100, 106);
    add_bucket(b, "2026-01-07", 14, 30, 105, 108, 95, 104);
    auto r = algo::run_crt_clock(b, cfg());
    check(r.pairs_examined == 0, "cross-session pair is rejected without an exchange calendar");
}
void test_nonadjacent_same_day_buckets_rejected() {
    std::vector<algo::Bar> bars;
    add_bucket(bars, "2026-01-05", 14, 30, 105, 110, 100, 106);
    // Gap from 13:30 ET to 15:30 ET; this must not become a sweep candle.
    add_bucket(bars, "2026-01-05", 20, 30, 104, 108, 95, 104, 8);
    auto c = cfg();
    c.buckets = {{570, 240}, {930, 120}};
    const auto r = algo::run_crt_clock(bars, c);
    check(r.ok && r.candles.size() == 2, "non-adjacent fixture has two complete candles");
    check(r.pairs_examined == 0 && r.trades.empty(), "same-day buckets with a gap are not paired");
}

std::vector<algo::Bar> overnight_fixture() {
    std::vector<algo::Bar> b;
    // 22:00 ET to 02:00 ET, then 02:00 to 06:00 ET (January = UTC-5).
    add_bucket(b, "2026-01-06", 3, 0, 105, 110, 100, 106);
    add_bucket(b, "2026-01-06", 7, 0, 104, 106, 101, 103, 15);
    b.push_back(mk(stamp("2026-01-06", 10, 45), 103, 106, 95, 105));
    b.push_back(mk(stamp("2026-01-06", 11, 0), 104, 105, 103, 104));
    b.push_back(mk(stamp("2026-01-06", 11, 15), 105, 111, 104, 110));
    return b;
}

algo::CrtClockConfig overnight_cfg() {
    auto c = cfg();
    c.buckets = {{240, 240}, {480, 240}};
    c.utc_sessions = {{"jan5", "2026-01-05T23:00:00Z", "2026-01-06T22:00:00Z"}};
    c.max_hold_hours = 4;
    return c;
}

void test_overnight_session_candles_and_hold() {
    auto b = overnight_fixture();
    auto c = overnight_cfg();
    auto r = algo::run_crt_clock(b, c);
    check(r.ok && r.candles.size() == 2 && r.candles[0].complete && r.candles[1].complete,
          "22 ET candle crosses midnight and both candles are complete");
    check(r.pairs_examined == 1 && r.trades.size() == 1,
          "adjacent candles across local midnight form a valid pair");
    if (!r.trades.empty())
        check(r.trades[0].entry_time == "2026-01-06T11:00:00Z",
              "overnight entry starts after sweep closes");

    c.max_hold_hours = 12; // 11Z + 12h would pass the 22Z session close.
    r = algo::run_crt_clock(b, c);
    check(r.ok && r.trades.empty() && r.skipped_session_end == 1,
          "overnight hold crossing the declared close is skipped");

    c = overnight_cfg();
    c.cutoff_date = "2026-01-06";
    r = algo::run_crt_clock(b, c);
    check(r.ok && r.trades.empty() && r.skipped_cutoff == 1,
          "cutoff uses signal local date, not the arbitrary session ID");

    c = overnight_cfg();
    b.erase(b.begin() + 6);
    r = algo::run_crt_clock(b, c);
    check(r.ok && r.incomplete_candles == 1 && r.pairs_examined == 0,
          "missing overnight bar makes its candle incomplete");
}

void test_utc_session_validation() {
    auto c = overnight_cfg();
    auto b = overnight_fixture();
    c.utc_sessions.push_back({"overlap", "2026-01-06T21:00:00Z", "2026-01-07T20:00:00Z"});
    check(!algo::run_crt_clock(b, c).ok, "overlapping UTC sessions refused");
    c = overnight_cfg();
    c.utc_sessions[0].end_utc = "2026-02-30T22:00:00Z";
    check(!algo::run_crt_clock(b, c).ok, "invalid calendar date refused");
    c = overnight_cfg();
    b.push_back(b.back());
    check(!algo::run_crt_clock(b, c).ok, "duplicate UTC bars refused");
    b = overnight_fixture();
    b.insert(b.begin(), mk("2026-01-05T22:45:00Z", 100, 101, 99, 100));
    check(!algo::run_crt_clock(b, c).ok, "bars outside declared sessions refused");
}

void test_session_tail_not_full_four_hours() {
    auto c = overnight_cfg();
    c.buckets = {{1200, 240}}; // 14:00 ET start, session ends at 17:00 ET.
    std::vector<algo::Bar> bars;
    add_bucket(bars, "2026-01-06", 19, 0, 105, 110, 100, 106, 12);
    const auto r = algo::run_crt_clock(bars, c);
    check(r.ok && r.candles.size() == 1 && !r.candles[0].complete &&
              r.candles[0].bars_seen == 12 && r.candles[0].bars_expected == 16,
          "three-hour tail is not a complete four-hour candle");
}

void test_utc_sessions_dst_offsets() {
    // Explicit UTC opens shift one hour when New York changes from EDT to EST.
    for (const auto &test : std::vector<std::pair<std::string, std::string>>{
             {"2026-10-29T22:00:00Z", "2026-10-29"},
             {"2026-11-02T23:00:00Z", "2026-11-02"}}) {
        std::string date; int minute = -1;
        check(algo::et_local_from_utc(test.first, date, minute) && date == test.second && minute == 1080,
              "declared session open converts to 18:00 ET across DST");
    }
    std::vector<algo::Bar> bars;
    add_bucket(bars, "2026-10-30", 2, 0, 105, 110, 100, 106);
    add_bucket(bars, "2026-10-30", 6, 0, 105, 109, 101, 106);
    add_bucket(bars, "2026-11-03", 3, 0, 105, 110, 100, 106);
    add_bucket(bars, "2026-11-03", 7, 0, 105, 109, 101, 106);
    auto c = overnight_cfg();
    c.utc_sessions = {{"edt", "2026-10-29T22:00:00Z", "2026-10-30T21:00:00Z"},
                      {"est", "2026-11-02T23:00:00Z", "2026-11-03T22:00:00Z"}};
    const auto r = algo::run_crt_clock(bars, c);
    check(r.ok && r.candles.size() == 4 && r.pairs_examined == 2,
          "session-relative candles align across DST and never pair across sessions");
}
void test_close_above_range_high_is_not_bullish() {
    auto b = bullish_fixture();
    // Replace the sweep bar: sweeps the low but closes ABOVE the range high (110).
    b[31] = mk(stamp("2026-01-05", 22, 15), 103, 112, 95, 111.5);
    const auto r = algo::run_crt_clock(b, cfg());
    check(r.trades.empty(), "a close above the range high must not qualify as bullish");
}

void test_close_outside_counted_in_both_direction_modes() {
    auto b = bullish_fixture();
    // Sweep below 100 but close exactly on the lower boundary.
    b[31] = mk(stamp("2026-01-05", 22, 15), 103, 106, 95, 100);
    auto c = cfg();
    auto r = algo::run_crt_clock(b, c);
    check(r.skipped_close_outside == 1 && r.trades.empty(), "outside close counted in both-side mode");
    c.allow_shorts = false;
    r = algo::run_crt_clock(b, c);
    check(r.skipped_close_outside == 1 && r.trades.empty(), "outside close counted in long-only mode");

    // A valid bearish reclaim is disabled, not an outside-range close.
    b[31] = mk(stamp("2026-01-05", 22, 15), 103, 112, 101, 105);
    r = algo::run_crt_clock(b, c);
    check(r.skipped_close_outside == 0 && r.trades.empty(), "disabled short is not an outside close");
}

void test_close_below_range_low_is_not_bearish() {
    std::vector<algo::Bar> b;
    add_bucket(b, "2026-01-05", 14, 30, 105, 110, 100, 106);
    add_bucket(b, "2026-01-05", 18, 30, 106, 111, 105, 107, 15);
    b.push_back(mk(stamp("2026-01-05", 22, 15), 106, 112, 99, 98.5)); // sweeps high, closes below low
    b.push_back(mk(stamp("2026-01-05", 22, 30), 100, 101, 99, 100));
    const auto r = algo::run_crt_clock(b, cfg());
    check(r.trades.empty(), "a close below the range low must not qualify as bearish");
}

void test_equality_is_not_inside() {
    auto b = bullish_fixture();
    b[31] = mk(stamp("2026-01-05", 22, 15), 103, 106, 95, 100.0); // closes exactly on the range low
    auto r = algo::run_crt_clock(b, cfg());
    check(r.trades.empty(), "close equal to the swept boundary is not 'inside'");

    auto b2 = bullish_fixture();
    b2[31] = mk(stamp("2026-01-05", 22, 15), 103, 111, 101, 110.0); // closes exactly on the high
    auto r2 = algo::run_crt_clock(b2, cfg());
    check(r2.trades.empty(), "close equal to the opposite boundary is not 'inside'");
}

void test_double_sided_sweep_skipped() {
    auto b = bullish_fixture();
    b[31] = mk(stamp("2026-01-05", 22, 15), 103, 115, 95, 105);
    const auto r = algo::run_crt_clock(b, cfg());
    check(r.trades.empty(), "double-sided sweep is skipped");
    check(r.skipped_double_sided == 1, "counted once");
}

// --- entry and lifecycle -----------------------------------------------------------
void test_missing_entry_bar_is_skipped() {
    auto b = bullish_fixture();
    b.erase(b.begin() + 32); // drop the 22:30 bar; 22:45 remains
    const auto r = algo::run_crt_clock(b, cfg());
    check(r.trades.empty(), "no entry without the exact expected bar");
    check(r.skipped_missing_entry_bar == 1, "counted as a missing entry bar");
}

void test_no_entry_while_position_open() {
    // Two signals in one session; the first trade is still open when the second entry bar arrives.
    std::vector<algo::Bar> b;
    add_bucket(b, "2026-01-05", 14, 30, 105, 110, 100, 106);          // range A
    add_bucket(b, "2026-01-05", 18, 30, 104, 106, 101, 103, 15);      // sweep A
    b.push_back(mk(stamp("2026-01-05", 22, 15), 103, 106, 95, 105));  // sweep low
    b.push_back(mk(stamp("2026-01-05", 22, 30), 104, 105, 103, 104)); // entry A
    // Trade stays open (no stop/target) while the next session forms a new signal.
    add_bucket(b, "2026-01-06", 14, 30, 104, 104.5, 103.5, 104);      // range B
    add_bucket(b, "2026-01-06", 18, 30, 104, 104.5, 103.5, 104, 15);  // sweep B
    b.push_back(mk(stamp("2026-01-06", 22, 15), 104, 104.4, 100, 103.8)); // sweeps low only
    b.push_back(mk(stamp("2026-01-06", 22, 30), 104, 104.5, 103.5, 104)); // would-be entry B
    auto c = cfg();
    c.max_hold_hours = 24; // the first trade is still open when the second signal fires
    const auto r = algo::run_crt_clock(b, c);
    check(!r.ok && r.error.find("missing 15-minute bar while holding") != std::string::npos,
          "gap while holding stops the run rather than assuming an exit");
}

void test_cutoff_blocks_long_and_short() {
    auto c = cfg();
    c.cutoff_date = "2026-01-05";
    const auto r = algo::run_crt_clock(bullish_fixture(), c);
    check(r.trades.empty(), "long entry blocked on the cutoff date");
    check(r.skipped_cutoff >= 1, "counted as cutoff");

    std::vector<algo::Bar> b;
    add_bucket(b, "2026-01-05", 14, 30, 105, 110, 100, 106);
    add_bucket(b, "2026-01-05", 18, 30, 106, 111, 105, 107, 15);
    b.push_back(mk(stamp("2026-01-05", 22, 15), 106, 112, 105, 108));
    b.push_back(mk(stamp("2026-01-05", 22, 30), 107, 108, 106, 107));
    const auto rs = algo::run_crt_clock(b, c);
    check(rs.trades.empty(), "short entry blocked on the cutoff date");
}

// --- execution model ---------------------------------------------------------------
void test_adverse_tick_rounding() {
    auto b = bullish_fixture();
    auto c = cfg();
    c.tick_size = 0.5;
    c.slippage_bps = 1;
    const auto r = algo::run_crt_clock(b, c);
    check(r.trades.size() == 1, "one trade");
    if (r.trades.size() == 1) {
        const auto &t = r.trades.front();
        near(std::fmod(t.entry, 0.5), 0.0, "entry sits on the tick", 1e-9);
        check(t.entry >= t.entry_reference, "a long entry rounds up, never down");
        check(t.exit <= t.exit_reference, "a long exit rounds down, never up");
    }
}

void test_slippage_decomposition() {
    auto c = cfg();
    c.slippage_bps = 10;
    c.fee = 2.5;
    const auto r = algo::run_crt_clock(bullish_fixture(), c);
    check(r.trades.size() == 1, "one trade");
    if (r.trades.size() == 1) {
        const auto &t = r.trades.front();
        near(t.net, t.gross_pre_slippage - t.slippage - t.fees,
             "net = pre-slippage - slippage - fees", 1e-6);
        check(t.slippage > 0, "slippage is a cost on a long entry and exit");
        near(t.fees, 5.0, "two sides of fees");
        check(t.gross_pre_slippage > t.net, "pre-slippage P&L exceeds net");
    }
}

void test_gap_through_stop_is_adverse() {
    auto b = bullish_fixture();
    b[33] = mk(stamp("2026-01-05", 22, 45), 90, 92, 88, 89); // opens far below the stop
    const auto r = algo::run_crt_clock(b, cfg());
    check(r.trades.size() == 1, "one trade");
    if (r.trades.size() == 1) {
        check(r.trades.front().gap_through_stop, "gap flagged");
        check(r.trades.front().exit_reference <= 90.0, "fills at the worse open, not the stop");
    }
}

void test_reconciliation() {
    const auto r = algo::run_crt_clock(bullish_fixture(), cfg());
    double sum = 0;
    for (const auto &t : r.trades)
        sum += t.net;
    near(r.end_equity - r.start_notional, sum, "equity change equals summed net", 1e-6);
}

// Bars for two consecutive 2-hour pairs inside one session, no gaps.
std::vector<algo::Bar> two_pair_day() {
    std::vector<algo::Bar> b;
    add_bucket(b, "2026-01-05", 14, 30, 105, 110, 100, 106, 8); // A range 100..110
    add_bucket(b, "2026-01-05", 16, 30, 104, 108, 103, 104, 7); // B
    b.push_back(mk(stamp("2026-01-05", 18, 15), 104, 107, 95, 105)); // B sweeps low, closes inside
    b.push_back(mk(stamp("2026-01-05", 18, 30), 104, 105, 103, 104)); // C first bar = entry A
    add_bucket(b, "2026-01-05", 18, 45, 104, 109, 104, 106, 7);      // rest of C, sweeps B high
    add_bucket(b, "2026-01-05", 20, 30, 104, 105, 103, 104, 5);      // D: would-be entry B
    return b;
}

void test_signal_while_position_open_is_skipped() {
    auto c = cfg();
    c.buckets = {{570, 120}, {690, 120}, {810, 120}, {930, 120}};
    c.max_hold_hours = 3; // trade 1 exits inside the data, after the second signal has formed
    const auto r = algo::run_crt_clock(two_pair_day(), c);
    check(r.ok, "run completes");
    check(r.trades.size() == 1, "only one trade is taken");
    check(r.skipped_open_position >= 1,
          "a signal whose candle closed while a position was open is skipped and counted");
}

std::vector<algo::Bar> open_ended_fixture() {
    std::vector<algo::Bar> b;
    add_bucket(b, "2026-01-05", 14, 30, 105, 110, 100, 106);
    add_bucket(b, "2026-01-05", 18, 30, 104, 106, 101, 103, 15);
    b.push_back(mk(stamp("2026-01-05", 22, 15), 103, 106, 95, 105)); // sweep low
    b.push_back(mk(stamp("2026-01-05", 22, 30), 104, 105, 103, 104)); // entry
    b.push_back(mk(stamp("2026-01-05", 22, 45), 104, 105, 103, 104)); // stays inside both levels
    b.push_back(mk(stamp("2026-01-05", 23, 0), 104, 105, 103, 104));
    return b;
}

void test_data_end_with_open_position_fails() {
    auto b = open_ended_fixture();
    auto c = cfg();
    c.max_hold_hours = 24; // never reaches the time exit before the data ends
    const auto r = algo::run_crt_clock(b, c);
    check(!r.ok, "an open position at the end of the data stops the run");
    check(r.error.find("data ended") != std::string::npos, "error names the missing exit");
}

void test_hold_within_session_skips_crossing_setups() {
    auto c = cfg();
    c.buckets = {{570, 120}, {690, 120}, {810, 120}, {930, 120}};
    c.max_hold_hours = 4; // 16 bars will not fit after a mid-session entry
    c.hold_within_session = true;
    c.session_windows = {{"2026-01-05", 570, 960}};
    const auto r = algo::run_crt_clock(two_pair_day(), c);
    check(r.trades.empty(), "a hold that would cross the session is not taken");
    check(r.skipped_session_end >= 1, "counted as a session-end skip");
}

void test_schedule_does_not_depend_on_future_data() {
    auto c = cfg(); c.hold_within_session = true;
    c.session_windows = {{"2026-01-05", 570, 1440}};
    c.max_hold_hours = 1;
    auto b = bullish_fixture();
    b.erase(b.begin() + 33); // expected 22:45 bar is missing after entry
    b.push_back(mk(stamp("2026-01-05", 23, 0), 104, 105, 103, 104));
    auto r = algo::run_crt_clock(b, c);
    check(!r.ok && r.error.find("missing 15-minute bar") != std::string::npos,
          "unexpected future gap fails the run, not a session skip");
    c.session_windows.clear();
    r = algo::run_crt_clock(b, c);
    check(!r.ok, "filter requires a schedule");
}
void test_max_hold_must_be_a_bar_multiple() {
    auto c = cfg();
    c.max_hold_hours = 1.1; // not a multiple of 15 minutes
    const auto r = algo::run_crt_clock(bullish_fixture(), c);
    check(!r.ok, "a holding period off the 15-minute grid is refused");
}
// --- invalid slipped entries -------------------------------------------------------
// The unslipped open can be inside both levels while the slippage-adjusted fill is not.
// Such a fill cannot be traded as specified: it begins already past the target. The stop
// cannot be crossed this way, because adverse slippage moves away from it, and an open
// already at or beyond the stop is caught by the gap check first (asserted below).
std::vector<algo::Bar> long_level_fixture(double entry_open) {
    std::vector<algo::Bar> b; // range 100..110, sweep low 95 -> long; stop 95, target 110
    add_bucket(b, "2026-01-05", 14, 30, 105, 110, 100, 106);
    add_bucket(b, "2026-01-05", 18, 30, 104, 106, 101, 103, 15);
    b.push_back(mk(stamp("2026-01-05", 22, 15), 103, 106, 95, 105));
    b.push_back(mk(stamp("2026-01-05", 22, 30), entry_open, entry_open + 1, entry_open - 1, entry_open));
    b.push_back(mk(stamp("2026-01-05", 22, 45), entry_open, entry_open + 1, entry_open - 1, entry_open));
    return b;
}

std::vector<algo::Bar> short_level_fixture(double entry_open) {
    std::vector<algo::Bar> b; // range 100..110, sweep high 115 -> short; stop 115, target 100
    add_bucket(b, "2026-01-05", 14, 30, 105, 110, 100, 106);
    add_bucket(b, "2026-01-05", 18, 30, 104, 106, 101, 103, 15);
    b.push_back(mk(stamp("2026-01-05", 22, 15), 108, 115, 103, 104));
    b.push_back(mk(stamp("2026-01-05", 22, 30), entry_open, entry_open + 1, entry_open - 1, entry_open));
    b.push_back(mk(stamp("2026-01-05", 22, 45), entry_open, entry_open + 1, entry_open - 1, entry_open));
    return b;
}

void test_long_entry_beyond_target_is_rejected() {
    auto c = cfg();
    c.slippage_bps = 600; // 104 * 1.06 = 110.24 -> 110.3, past the 110 target
    auto r = algo::run_crt_clock(long_level_fixture(104), c);
    check(r.ok, "long beyond-target run completes");
    check(r.trades.empty(), "long fill beyond target creates no trade");
    check(r.skipped_entry_beyond_level == 1, "long beyond-target entry has its own skip reason");
    check(r.skipped_gap_beyond_target == 0, "long beyond-target entry is not a gap skip");
}

void test_long_entry_equal_to_target_is_rejected() {
    auto c = cfg();
    c.slippage_bps = 575; // 104 * 1.0575 = 109.98 -> 110.0, exactly the target
    auto r = algo::run_crt_clock(long_level_fixture(104), c);
    check(r.ok, "long target-equality run completes");
    check(r.trades.empty(), "fill equal to the target is rejected, not accepted as a win");
    check(r.skipped_entry_beyond_level == 1, "target-equality entry is counted");
}

void test_short_entry_beyond_target_is_rejected() {
    auto c = cfg();
    c.slippage_bps = 600; // 101 * 0.94 = 94.94 -> 94.9, past the 100 target
    auto r = algo::run_crt_clock(short_level_fixture(101), c);
    check(r.ok, "short beyond-target run completes");
    check(r.trades.empty(), "short fill beyond target creates no trade");
    check(r.skipped_entry_beyond_level == 1, "short beyond-target entry is counted");
}

void test_short_entry_equal_to_target_is_rejected() {
    auto c = cfg();
    c.slippage_bps = 94; // 101 * 0.9906 = 100.0506 -> 100.0, exactly the target
    auto r = algo::run_crt_clock(short_level_fixture(101), c);
    check(r.ok, "short target-equality run completes");
    check(r.trades.empty(), "short fill equal to the target is rejected");
    check(r.skipped_entry_beyond_level == 1, "short target-equality entry is counted");
}

void test_entry_at_stop_remains_a_gap_skip() {
    auto c = cfg();
    c.slippage_bps = 200;
    auto l = algo::run_crt_clock(long_level_fixture(95.0), c); // open == stop
    check(l.skipped_gap_beyond_target == 1 && l.skipped_entry_beyond_level == 0,
          "long open at the stop is a gap skip, not an entry-beyond-level skip");
    auto s = algo::run_crt_clock(short_level_fixture(115.0), c); // open == stop
    check(s.skipped_gap_beyond_target == 1 && s.skipped_entry_beyond_level == 0,
          "short open at the stop is a gap skip, not an entry-beyond-level skip");
}

void test_valid_slipped_entry_still_exits_on_entry_bar() {
    auto c = cfg();
    c.slippage_bps = 2;
    auto b = long_level_fixture(104);
    b[b.size() - 2] = mk(stamp("2026-01-05", 22, 30), 104, 111, 103, 110.5); // target hit at entry
    auto r = algo::run_crt_clock(b, c);
    check(r.ok && r.trades.size() == 1, "valid slipped entry still trades");
    check(r.skipped_entry_beyond_level == 0, "valid slipped entry is not rejected");
    const auto &t = r.trades.front();
    near(t.entry, 104.1, "slipped entry fill rounds adversely");
    check(t.bars_held == 1 && t.exit_reason == "target", "entry-bar target exit is preserved");
    near(t.exit, 109.9, "target exit rounds adversely");
    near(t.gross_pre_slippage, 600, "entry-bar exit gross");
    near(t.slippage, 20, "entry-bar exit slippage");
    near(t.net, 575, "entry-bar exit net");
}

} // namespace

int main() {
    test_timezone_instants();
    test_long_entry_beyond_target_is_rejected();
    test_long_entry_equal_to_target_is_rejected();
    test_short_entry_beyond_target_is_rejected();
    test_short_entry_equal_to_target_is_rejected();
    test_entry_at_stop_remains_a_gap_skip();
    test_valid_slipped_entry_still_exits_on_entry_bar();
    test_duplicate_off_grid_and_missing();
    test_missing_bar_makes_candle_incomplete();
    test_missing_full_session_does_not_pair();
    test_cross_session_pair_rejected();
    test_nonadjacent_same_day_buckets_rejected();
    test_overnight_session_candles_and_hold();
    test_utc_session_validation();
    test_session_tail_not_full_four_hours();
    test_utc_sessions_dst_offsets();
    test_close_above_range_high_is_not_bullish();
    test_close_outside_counted_in_both_direction_modes();
    test_close_below_range_low_is_not_bearish();
    test_equality_is_not_inside();
    test_double_sided_sweep_skipped();
    test_missing_entry_bar_is_skipped();
    test_no_entry_while_position_open();
    test_cutoff_blocks_long_and_short();
    test_signal_while_position_open_is_skipped();
    test_data_end_with_open_position_fails();
    test_hold_within_session_skips_crossing_setups();
    test_max_hold_must_be_a_bar_multiple();
    test_schedule_does_not_depend_on_future_data();
    test_adverse_tick_rounding();
    test_slippage_decomposition();
    test_gap_through_stop_is_adverse();
    test_reconciliation();
    if (failures) {
        std::fprintf(stderr, "%d clock-CRT check(s) failed\n", failures);
        return 1;
    }
    std::printf("Clock CRT (corrected): timezone instants, grid validation, signal boundaries, "
                "equality, missing entry bar, overlapping positions, cutoff, adverse rounding, "
                "slippage decomposition and reconciliation passed\n");
    return 0;
}
