// External-baseline file format: durability, tamper detection, duplicate records, account
// binding and staleness. No broker involved - these are the guarantees that make a
// baseline safe to reconcile against.
#include "ExternalBaseline.hpp"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <sys/stat.h>

using namespace algo;

namespace {
int checks = 0;
int failures = 0;

void check(bool condition, const std::string &what) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << "FAILED: " << what << "\n";
    }
}

template <typename Fn> void throws(Fn fn, const std::string &what, const std::string &needle = {}) {
    ++checks;
    try {
        fn();
        ++failures;
        std::cerr << "FAILED (no throw): " << what << "\n";
    } catch (const std::exception &e) {
        if (!needle.empty() && std::string(e.what()).find(needle) == std::string::npos) {
            ++failures;
            std::cerr << "FAILED (message): " << what << " -> " << e.what() << "\n";
        }
    }
}

std::string read(const std::string &path) {
    std::ifstream in(path);
    std::stringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}
void write(const std::string &path, const std::string &text) {
    std::ofstream out(path, std::ios::trunc);
    out << text;
}

struct TempDir {
    std::string root;
    TempDir() {
        char pattern[] = "/tmp/algo-baseline-XXXXXX";
        root = ::mkdtemp(pattern);
        if (root.empty())
            throw std::runtime_error("mkdtemp failed");
    }
    ~TempDir() { std::filesystem::remove_all(root); }
    std::string file(const std::string &name) const { return root + "/" + name; }
};

ExternalHolding aapl(std::uint64_t ticker = 7) {
    ExternalHolding h;
    h.ticker = ticker;
    h.con_id = 265598;
    h.symbol = "AAPL";
    h.sec_type = "STK";
    h.exchange = "SMART";
    h.currency = "USD";
    h.multiplier = 1;
    h.quantity = 1;
    h.mark_price = 345.6;
    h.mark_s = 1796000000;
    h.verified_s = 1796000000;
    return h;
}

ExternalBaseline baseline_for(const std::string &account) {
    ExternalBaseline b;
    b.account_mask = account;
    b.account_fingerprint = account_fingerprint(account);
    b.created_s = 1796000000;
    b.updated_s = 1796000000;
    b.note = "operator confirmed a manual AAPL holding";
    b.holdings = {aapl()};
    return b;
}

void test_round_trip(const std::string &account) {
    TempDir dir;
    const auto path = dir.file("b.baseline");
    auto original = baseline_for(account);
    save_baseline(path, original);
    const auto loaded = load_baseline(path, account, 1796000100, 0);
    check(loaded.holdings.size() == 1, "one holding survives the round trip");
    check(loaded.holdings[0].symbol == "AAPL", "symbol survives");
    check(loaded.holdings[0].con_id == 265598, "con_id survives");
    check(std::abs(loaded.holdings[0].quantity - 1) < 1e-12, "signed quantity survives");
    check(std::abs(loaded.holdings[0].mark_price - 345.6) < 1e-6, "mark price survives");
    check(loaded.checksum.size() == 16, "checksum recorded");
    check(loaded.account_fingerprint == account_fingerprint(account), "fingerprint bound to account");

    const std::string text = read(path);
    check(text.find(account) == std::string::npos, "the account id itself is never written to disk");
    check(text.find(masked_account(account)) != std::string::npos, "the masked label is written");
    check(text.starts_with("algo-external-baseline v1"), "versioned header");
    struct stat st {};
    check(::stat(path.c_str(), &st) == 0 && (st.st_mode & 0777) != 0777, "baseline is not world-writable");
}

void test_tampering(const std::string &account) {
    TempDir dir;
    const auto path = dir.file("t.baseline");
    save_baseline(path, baseline_for(account));
    std::string text = read(path);
    const auto pos = text.find("holding|");
    const auto bar = text.find('|', text.find('|', pos + 8) + 1);
    text.replace(bar + 1, 1, "9"); // quantity 1 -> 9 without fixing the checksum
    write(path, text);
    throws([&] { load_baseline(path, account, 1796000100, 0); }, "edited file is refused", "checksum");

    auto truncated = read(dir.file("t.baseline"));
    truncated.resize(truncated.size() / 2);
    write(path, truncated);
    throws([&] { load_baseline(path, account, 1796000100, 0); }, "truncated file is refused");
}

void test_duplicate_records(const std::string &account) {
    TempDir dir;
    const auto path = dir.file("d.baseline");
    auto b = baseline_for(account);
    b.holdings.push_back(aapl()); // same ticker twice
    throws([&] { save_baseline(path, b); }, "duplicate ticker refused at write", "duplicate");

    // A hand-written file that declares one holding but lists two must also fail.
    auto single = baseline_for(account);
    save_baseline(path, single);
    std::string text = read(path);
    const auto lines = text.find("checksum");
    text.insert(lines, single.holdings[0].render() + "\n");
    write(path, text);
    throws([&] { load_baseline(path, account, 1796000100, 0); }, "duplicate records refused at load");

    // Declared count disagreeing with the record count.
    auto other = baseline_for(account);
    save_baseline(path, other);
    std::string mismatch = read(path);
    const auto count_pos = mismatch.find("holdings 1");
    mismatch.replace(count_pos, 10, "holdings 2");
    write(path, mismatch);
    throws([&] { load_baseline(path, account, 1796000100, 0); }, "holding count mismatch refused");
}

void test_account_binding(const std::string &account) {
    TempDir dir;
    const auto path = dir.file("a.baseline");
    save_baseline(path, baseline_for(account));
    throws([&] { load_baseline(path, "DU9999999", 1796000100, 0); }, "baseline cannot be applied to another account",
           "different account");
}

void test_staleness(const std::string &account) {
    TempDir dir;
    const auto path = dir.file("s.baseline");
    save_baseline(path, baseline_for(account));
    load_baseline(path, account, 1796000000 + 86400, 7 * 86400); // one day old: fine
    throws([&] { load_baseline(path, account, 1796000000 + 30 * 86400, 7 * 86400); },
           "30-day-old baseline is refused", "re-approve");
    load_baseline(path, account, 1796000000 + 30 * 86400, 0); // 0 disables the age check
    ++checks;
}

void test_missing_and_empty(const std::string &account) {
    TempDir dir;
    throws([&] { load_baseline(dir.file("nope"), account, 1796000100, 0); }, "missing baseline is an error",
           "no external baseline");
    ExternalBaseline empty;
    empty.note = "";
    throws([&] { save_baseline(dir.file("e"), empty); }, "empty silent baseline refused", "note");
    empty.note = "account verified clean on 2026-11-30";
    empty.updated_s = 1796000000;
    empty.created_s = 1796000000;
    empty.account_fingerprint = account_fingerprint(account);
    save_baseline(dir.file("e"), empty);
    const auto loaded = load_baseline(dir.file("e"), account, 1796000100, 0);
    check(loaded.holdings.empty(), "an explicitly empty baseline is allowed with a note");
}

void test_metadata_validation() {
    auto bad = aapl();
    bad.multiplier = 0;
    throws([&] { ExternalHolding::parse(bad.render()); }, "zero multiplier refused", "multiplier");
    bad = aapl();
    bad.quantity = 0;
    throws([&] { ExternalHolding::parse(bad.render()); }, "zero quantity refused", "non-zero");
    bad = aapl();
    bad.mark_price = 0;
    throws([&] { ExternalHolding::parse(bad.render()); }, "no mark price refused", "mark price");
    bad = aapl();
    bad.con_id = 0;
    throws([&] { ExternalHolding::parse(bad.render()); }, "no con_id refused", "con_id");
    bad = aapl();
    bad.symbol = "AA|PL";
    throws([&] { ExternalHolding::parse(bad.render()); }, "separator in a field refused");
    const auto short_holding = aapl();
    ExternalHolding h = ExternalHolding::parse(short_holding.render());
    h.quantity = -2; // short holdings are allowed and stay signed
    const auto round = ExternalHolding::parse(h.render());
    check(round.quantity == -2, "short quantity stays negative");
}

void test_overwrite_is_atomic(const std::string &account) {
    TempDir dir;
    const auto path = dir.file("o.baseline");
    save_baseline(path, baseline_for(account));
    auto second = baseline_for(account);
    second.holdings[0].quantity = 3;
    second.updated_s = 1796000500;
    save_baseline(path, second);
    const auto loaded = load_baseline(path, account, 1796000600, 0);
    check(loaded.holdings[0].quantity == 3, "re-approval replaces the baseline");
    check(!std::filesystem::exists(path + ".tmp"), "no temporary file is left behind");
}

} // namespace

int main() {
    const std::string account = "DU1234567";
    test_round_trip(account);
    test_tampering(account);
    test_duplicate_records(account);
    test_account_binding(account);
    test_staleness(account);
    test_missing_and_empty(account);
    test_metadata_validation();
    test_overwrite_is_atomic(account);
    if (failures == 0) {
        std::cout << "External baseline: format, durability, tamper and staleness checks passed (" << checks
                  << " checks)\n";
        return 0;
    }
    std::cerr << failures << " of " << checks << " checks failed\n";
    return 1;
}
