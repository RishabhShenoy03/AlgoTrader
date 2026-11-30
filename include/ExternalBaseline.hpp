#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace algo {

// An external holding is a position that exists in the broker account but was not opened
// by this algorithm. It is only ever usable when an operator approved it in a durable
// baseline file; the engine never infers legitimacy from the broker's own say-so, and
// never adopts, closes or offsets it.
struct ExternalHolding {
    std::uint64_t ticker{};      // internal id, must exist in the run's catalogue
    long con_id{};               // broker contract identity
    std::string symbol, sec_type{"STK"}, exchange{"SMART"}, currency{"USD"};
    double multiplier{1};
    double quantity{};           // signed: negative is short
    double mark_price{};         // price per unit observed at approval
    std::int64_t mark_s{};       // when that price was observed
    // Provenance of mark_price: "quote" (delayed top-of-book), "close" (last daily bar),
    // or "operator". A mark whose source is unknown is not usable for exposure maths.
    std::string mark_source{"quote"};
    std::int64_t verified_s{};   // when the operator confirmed the holding at the broker

    std::string render() const;   // one line; '|' separated
    static ExternalHolding parse(const std::string &line);
};

// Durable, operator-approved inventory. The account is stored as a masked label plus a
// fingerprint so the file can prove which account it belongs to without writing the
// account id to disk.
struct ExternalBaseline {
    std::string account_mask;
    std::string account_fingerprint;
    std::int64_t created_s{};
    std::int64_t updated_s{};
    std::string note;                       // why this was approved
    std::vector<ExternalHolding> holdings;  // empty is legal: an explicit "account is clean"
    std::string checksum;

    const ExternalHolding *by_ticker(std::uint64_t ticker) const;
    const ExternalHolding *by_con_id(long con_id) const;
    double quantity(std::uint64_t ticker) const;
    std::string render() const;             // whole file, checksum line included
};

std::string fnv1a_hex(const std::string &text);
// Short stable fingerprint of an account id. Not a security control: it exists so a
// baseline file cannot be applied to a different account by accident.
std::string account_fingerprint(const std::string &account);
std::string masked_account(const std::string &account);

// Default location outside the repository: account state, not source.
std::string default_baseline_path(const std::string &account);

// Parses and verifies a baseline for `account`. Throws on a checksum mismatch, a foreign
// or unreadable file, duplicate entries, missing metadata, or an approval older than
// `max_age_s` (0 disables the age check). Never returns a partially trusted baseline.
// Parses and verifies the text form (checksum, duplicates, required metadata). Does not
// check the account or the approval age; load_baseline adds those.
ExternalBaseline parse_baseline_text(const std::string &text);

ExternalBaseline load_baseline(const std::string &path, const std::string &account,
                               std::int64_t now_s, std::int64_t max_age_s);

// Atomic write: temp file, fsync, rename, fsync of the directory entry. The checksum is
// recomputed here so a hand-edited file cannot be installed through save().
void save_baseline(const std::string &path, ExternalBaseline baseline);

} // namespace algo
