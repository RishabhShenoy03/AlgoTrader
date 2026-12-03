#pragma once
// Prop-firm evaluation and funded-phase accounting, deliberately independent of any broker
// adapter and of any strategy. The rules come from a versioned configuration file, because
// one firm's thresholds are not another's - nothing here is a universal truth.
//
// The simulator consumes chronological events (fills, close marks, intrabar extremes) and
// keeps the account measures the firm actually uses:
//   balance   - cash, after commissions and fees, realised P&L only
//   unrealised - open position marked at the last price given
//   equity    - balance + unrealised (the breach measure when the rules say unrealised counts)
// plus the firm's loss threshold, contract limit, session window, daily flatten, the profit
// target (with any consistency uplift) and the pass/fail verdict.
#include <cstdint>
#include <string>
#include <vector>

namespace algo::prop {

// How the maximum-loss threshold moves. Topstep's standard Combine is TrailingEod; a static
// product exists too, and some firms trail intraday equity. Do not assume one.
enum class MllMode { TrailingEod, TrailingIntraday, Static };
// How the consistency condition is expressed. Topstep's published text is ambiguous: the
// rule reads "55% of Profit Target" while its formula reads "Best Day / Total Profit". Both
// are implemented; the chosen one is part of the configuration, not a default truth.
enum class ConsistencyMode { Off, PercentOfProfitTarget, PercentOfTotalProfit };

struct Rules {
    std::string name{"unnamed"};
    std::string version{"0"};
    std::string source;                   // where these numbers came from, with a date
    double starting_balance{50000.0};
    double profit_target{3000.0};
    double max_loss_limit{2000.0};        // distance below the starting balance
    MllMode mll_mode{MllMode::TrailingEod};
    bool mll_locks_at_start_balance{true};
    bool unrealized_counts{true};         // does open P&L count toward a breach?
    ConsistencyMode consistency{ConsistencyMode::PercentOfProfitTarget};
    double consistency_threshold{0.55};
    int min_trading_days{2};
    int max_contracts_mini{5};
    int micro_per_mini{10};
    bool instrument_is_micro{false};      // cap is then max_contracts_mini * micro_per_mini
    double daily_loss_limit{0.0};         // 0 = none
    // Session, expressed in the venue's local clock. 17:00 -> 15:10 next day is a trading
    // day that starts the evening before; minutes are minutes-of-local-day.
    int session_utc_offset_minutes{-360}; // CT standard time; -300 under DST (used when session_tz is empty)
    // When set (e.g. "America/Chicago"), local time comes from the system tz database and DST
    // is handled; the fixed offset above is then ignored. Review finding: a fixed offset puts
    // the 15:10 flatten and the 17:00 day roll one hour off for ~8 months a year.
    std::string session_tz;
    int session_open_minute{17 * 60};
    int session_close_minute{15 * 60 + 10};
    int no_new_after_minute{15 * 60 + 8};
    bool flatten_at_close{true};
    double commission_per_contract_side{0.0};
    double exchange_fee_per_contract_side{0.0};
    double slippage_ticks{0.0};
    double tick_size{0.25};
    double tick_value{0.50};              // cash per tick per contract at 1x
    // Funded phase. Modelled separately from the evaluation: passing is not a payout.
    double funded_payout_cap{2000.0};
    int funded_winning_days_required{5};
    double funded_min_winning_day{150.0};
    double funded_split{0.90};
};

Rules load_rules(const std::string &path);
std::string to_string(MllMode mode);
std::string to_string(ConsistencyMode mode);

struct Event {
    std::int64_t ts{};
    std::string kind;    // fill, mark, threshold, breach, flatten, day, pass, fail, reject, note
    std::string detail;
    double equity{};
};

struct Status {
    double balance{};
    double realised{};
    double unrealised{};
    double equity{};
    double mll{};
    double peak_eod_balance{};
    double best_day{};
    double today_pnl{};
    int position{};
    int trading_days{};
    bool passed{};
    bool failed{};
    bool day_locked{};    // daily loss limit hit: flat, no new trades today
    std::string verdict{"evaluating"};
};

class Simulator {
  public:
    Simulator(Rules rules, std::int64_t start_ts);

    const Rules &rules() const noexcept { return rules_; }
    // Chronological inputs. Every one of them first rolls the trading day if the local date
    // changed, so an end-of-day threshold update cannot be skipped by a quiet overnight gap.
    void fill(std::int64_t ts, bool buy, int contracts, double price);
    void mark(std::int64_t ts, double price);
    void extremes(std::int64_t ts, double high, double low);
    // Finalise the current trading day (last bar of the data set).
    void finish(std::int64_t ts);
    // Does the firm's clock allow a new entry right now?
    bool can_trade(std::int64_t ts) const;
    int contracts_remaining() const;

    Status status() const;
    double effective_target() const;
    const std::vector<Event> &events() const noexcept { return events_; }

  private:
    void roll(std::int64_t ts);
    void end_day(std::int64_t ts);
    void enforce_close(std::int64_t ts);
    void check_breach(std::int64_t ts, double price);
    void try_pass();
    double multiplier() const { return rules_.tick_value / rules_.tick_size; }
    double fee_per_contract() const {
        return rules_.commission_per_contract_side + rules_.exchange_fee_per_contract_side;
    }
    std::int64_t local_seconds(std::int64_t ts) const;
    int local_minute(std::int64_t ts) const;
    std::int64_t day_key(std::int64_t ts) const;
    void log(std::int64_t ts, const std::string &kind, const std::string &detail);
    void flatten(std::int64_t ts, double price, const std::string &why);

    Rules rules_;
    std::int64_t day_{};
    double balance_{};
    double realised_{};
    double peak_eod_{};
    double mll_{};
    double best_day_{};
    double day_start_balance_{};
    double day_realised_{};
    int position_{};
    double avg_price_{};
    double last_price_{};
    int trading_days_{};
    bool passed_{};
    bool failed_{};
    bool day_locked_{};
    bool day_ended_{};
    std::string verdict_{"evaluating"};
    std::vector<Event> events_;
};

// The funded phase is a different rule set: no profit target, a loss threshold that locks at
// zero on a funded account, and payouts that need winning days. Modelled only as far as the
// published numbers allow; anything not configured is reported as unmodelled.
struct FundedRules {
    double starting_balance{0.0};
    double payout_cap{2000.0};
    int winning_days_required{5};
    double min_winning_day{150.0};
    double profit_split{0.90};
};

struct FundedStatus {
    int winning_days{};
    double balance{};
    bool payout_eligible{};
    double max_payout{};
    double trader_share{};
};

class FundedAccount {
  public:
    explicit FundedAccount(FundedRules rules, double starting_balance);
    // One call per funded trading day, with that day's net P&L.
    void on_day(double net_pnl);
    FundedStatus status() const;

  private:
    FundedRules rules_;
    double balance_{};
    int winning_days_{};
};

} // namespace algo::prop
