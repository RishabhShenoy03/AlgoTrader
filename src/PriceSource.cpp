#include "PriceSource.hpp"
#include <cmath>
#include <stdexcept>

namespace algo {

std::string to_string(PriceSource source) {
    switch (source) {
    case PriceSource::Live: return "live";
    case PriceSource::Delayed: return "delayed";
    case PriceSource::Close: return "close";
    case PriceSource::Operator: return "operator";
    case PriceSource::Missing: return "missing";
    }
    return "missing";
}

PriceSource price_source_from_string(const std::string &text) {
    if (text == "live")
        return PriceSource::Live;
    if (text == "delayed" || text == "quote") // "quote" predates the source split
        return PriceSource::Delayed;
    if (text == "close")
        return PriceSource::Close;
    if (text == "operator")
        return PriceSource::Operator;
    if (text == "missing")
        return PriceSource::Missing;
    throw std::invalid_argument("unknown price source: " + text);
}

bool price_is_current(PriceSource source) {
    return source == PriceSource::Live || source == PriceSource::Delayed;
}

std::string price_problem(const PriceMark &mark, std::int64_t now_s, const PricePolicy &policy,
                          bool for_order) {
    if (mark.source == PriceSource::Missing)
        return "no usable market price";
    if (!(mark.price > 0) || !std::isfinite(mark.price))
        return "price is not a positive number";
    if (mark.as_of_s <= 0)
        return "price has no observation time";
    if (mark.as_of_s > now_s + 5 * 60)
        return "price is timestamped in the future";
    const auto age = now_s - mark.as_of_s;
    switch (mark.source) {
    case PriceSource::Live:
        if (age > policy.max_live_age_s)
            return "live quote is " + std::to_string(age) + "s old (limit " +
                   std::to_string(policy.max_live_age_s) + "s)";
        break;
    case PriceSource::Delayed:
        if (age > policy.max_delayed_age_s)
            return "delayed quote is " + std::to_string(age) + "s old (limit " +
                   std::to_string(policy.max_delayed_age_s) + "s)";
        break;
    case PriceSource::Close:
        if (age > policy.max_close_age_s)
            return "daily close is " + std::to_string(age / 86400) + " days old (limit " +
                   std::to_string(policy.max_close_age_s / 86400) + " days)";
        break;
    case PriceSource::Operator:
        if (age > policy.max_operator_age_s)
            return "operator mark is " + std::to_string(age / 3600) + "h old (limit " +
                   std::to_string(policy.max_operator_age_s / 3600) + "h)";
        break;
    case PriceSource::Missing:
        return "no usable market price";
    }
    if (for_order && !price_is_current(mark.source) && !policy.allow_non_live_order_price)
        return std::string("a ") + to_string(mark.source) +
               " mark cannot price a new order; it is not a current quote";
    return {};
}

double price_uncertainty(const PriceMark &mark, const PricePolicy &policy) {
    switch (mark.source) {
    case PriceSource::Live: return 0.0;
    case PriceSource::Delayed: return policy.delayed_uncertainty_bps / 10000.0;
    case PriceSource::Close: return policy.close_uncertainty_bps / 10000.0;
    case PriceSource::Operator: return policy.operator_uncertainty_bps / 10000.0;
    case PriceSource::Missing: return 0.0;
    }
    return 0.0;
}

} // namespace algo
