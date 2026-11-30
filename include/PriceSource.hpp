#pragma once
#include <cstdint>
#include <string>

namespace algo {

// Where a price came from. The distinction matters: a daily close can measure an existing
// holding's exposure, but it must never price a new order, and a delayed quote carries an
// unknown lag that has to be bounded rather than assumed away.
enum class PriceSource {
    Live,      // streaming top-of-book from the broker's live feed
    Delayed,   // broker's delayed feed: usable, but with a lag that is not contractual
    Close,     // last daily bar from historical data
    Operator,  // typed in by a human, with a stated timestamp
    Missing    // nothing usable
};

std::string to_string(PriceSource source);
// Parses the wire form ("live", "delayed", "close", "operator", "quote" as a legacy
// synonym for delayed). Throws on anything else rather than guessing.
PriceSource price_source_from_string(const std::string &text);

// Freshness and uncertainty policy. Defaults are deliberately conservative; every one is
// configurable by the caller that knows its venue.
struct PricePolicy {
    std::int64_t max_live_age_s{60};
    std::int64_t max_delayed_age_s{960}; // 15-minute nominal lag plus one minute of grace
    std::int64_t max_close_age_s{5 * 86400};
    std::int64_t max_operator_age_s{86400};
    // How much the true price could differ from what we hold, used to widen exposure.
    double delayed_uncertainty_bps{25};
    double close_uncertainty_bps{200};
    double operator_uncertainty_bps{500};
    // May a Close/Operator mark price a *new order*? Off by default: sizing an order from a
    // day-old close is exactly the silent assumption this type exists to prevent.
    bool allow_non_live_order_price{false};
};

struct PriceMark {
    double price{};
    PriceSource source{PriceSource::Missing};
    std::int64_t as_of_s{};
};

// Empty string when the mark may be used under the policy, otherwise the reason it may not.
// `for_order` selects the stricter rule: a close or operator mark is not a current quote.
std::string price_problem(const PriceMark &mark, std::int64_t now_s, const PricePolicy &policy,
                          bool for_order);
// Fraction (not bps) by which exposure is widened for this source's uncertainty.
double price_uncertainty(const PriceMark &mark, const PricePolicy &policy);
// True only for Live and Delayed: the sources that describe a tradable moment.
bool price_is_current(PriceSource source);

} // namespace algo
