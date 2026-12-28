#include "ExternalBaseline.hpp"
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unistd.h>

namespace algo {
namespace {

constexpr const char *kHeader = "algo-external-baseline v1";

std::string clean(const std::string &text, const char *what) {
    for (char c : text)
        if (c == '|' || c == '\n' || c == '\r')
            throw std::invalid_argument(std::string(what) + " may not contain '|' or newlines");
    return text;
}

double number(const std::string &text, const char *what) {
    std::size_t used = 0;
    const double value = std::stod(text, &used);
    if (used != text.size() || !std::isfinite(value))
        throw std::invalid_argument(std::string("invalid ") + what + ": " + text);
    return value;
}

long integer(const std::string &text, const char *what) {
    std::size_t used = 0;
    const long value = std::stol(text, &used);
    if (used != text.size())
        throw std::invalid_argument(std::string("invalid ") + what + ": " + text);
    return value;
}

std::vector<std::string> split(const std::string &line, char sep) {
    std::vector<std::string> out;
    std::string field;
    std::istringstream in(line);
    while (std::getline(in, field, sep))
        out.push_back(field);
    return out;
}

double money(double v) {
    char buffer[64];
    std::snprintf(buffer, sizeof buffer, "%.6f", v);
    return std::stod(buffer);
}

void fsync_dir(const std::filesystem::path &path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY);
    if (fd < 0)
        throw std::runtime_error("cannot open directory for fsync: " + path.string());
    ::fsync(fd);
    ::close(fd);
}

} // namespace

std::string fnv1a_hex(const std::string &text) {
    std::uint64_t hash = 1469598103934665603ULL;
    for (unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%016llx", static_cast<unsigned long long>(hash));
    return buffer;
}

std::string masked_account(const std::string &account) {
    if (account.size() <= 5)
        return "****";
    return account.substr(0, 4) + "****" + account.substr(account.size() - 1);
}

std::string account_fingerprint(const std::string &account) {
    return fnv1a_hex("algo-account:" + account);
}

std::string default_baseline_path(const std::string &account) {
    return (std::filesystem::path(std::getenv("HOME") ? std::getenv("HOME") : ".") /
            ".local/share/algotrader/external-baselines" /
            (account_fingerprint(account).substr(0, 12) + ".baseline"))
        .string();
}

std::string ExternalHolding::render() const {
    std::ostringstream out;
    out << "holding|" << ticker << '|' << clean(symbol, "symbol") << '|' << clean(sec_type, "sec_type")
        << '|' << clean(exchange, "exchange") << '|' << clean(currency, "currency") << '|'
        << money(multiplier) << '|' << money(quantity) << '|' << money(mark_price) << '|' << mark_s
        << '|' << clean(mark_source, "mark source") << '|' << verified_s << '|' << con_id;
    return out.str();
}

ExternalHolding ExternalHolding::parse(const std::string &line) {
    const auto f = split(line, '|');
    if (f.size() != 13 || f[0] != "holding")
        throw std::invalid_argument("malformed holding record: " + line);
    ExternalHolding h;
    h.ticker = static_cast<std::uint64_t>(integer(f[1], "ticker"));
    h.symbol = f[2];
    h.sec_type = f[3];
    h.exchange = f[4];
    h.currency = f[5];
    h.multiplier = number(f[6], "multiplier");
    h.quantity = number(f[7], "quantity");
    h.mark_price = number(f[8], "mark price");
    h.mark_s = integer(f[9], "mark time");
    h.mark_source = f[10];
    h.verified_s = integer(f[11], "verification time");
    h.con_id = integer(f[12], "con_id");
    if (h.ticker == 0 || h.con_id <= 0)
        throw std::invalid_argument("holding needs a ticker and a con_id");
    if (h.symbol.empty() || h.currency.empty())
        throw std::invalid_argument("holding needs a symbol and a currency");
    if (!(h.multiplier > 0) || !(h.mark_price > 0))
        throw std::invalid_argument("holding needs a positive multiplier and mark price");
    if (std::abs(h.quantity) < 1e-9)
        throw std::invalid_argument("holding quantity must be non-zero; omit the record instead");
    if (h.verified_s <= 0)
        throw std::invalid_argument("holding needs a verification timestamp");
    // "quote", "close" and "operator" are the canonical labels; "delayed"/"live" are what the
    // baseline preview writes from a top-of-book quote and mean the same as "quote".
    if (h.mark_source == "delayed" || h.mark_source == "live")
        h.mark_source = "quote";
    if (h.mark_source != "quote" && h.mark_source != "close" && h.mark_source != "operator")
        throw std::invalid_argument("holding needs a known mark source (quote, close, operator)");
    return h;
}

const ExternalHolding *ExternalBaseline::by_ticker(std::uint64_t ticker) const {
    for (const auto &h : holdings)
        if (h.ticker == ticker)
            return &h;
    return nullptr;
}

const ExternalHolding *ExternalBaseline::by_con_id(long con_id) const {
    for (const auto &h : holdings)
        if (h.con_id == con_id)
            return &h;
    return nullptr;
}

double ExternalBaseline::quantity(std::uint64_t ticker) const {
    const auto *h = by_ticker(ticker);
    return h ? h->quantity : 0.0;
}

std::string ExternalBaseline::render() const {
    std::ostringstream out;
    out << kHeader << '\n';
    out << "account-mask " << masked_account(account_mask) << '\n';
    out << "account-fingerprint " << account_fingerprint << '\n';
    out << "created " << created_s << '\n';
    out << "updated " << updated_s << '\n';
    out << "note " << clean(note, "note") << '\n';
    out << "holdings " << holdings.size() << '\n';
    for (const auto &h : holdings)
        out << h.render() << '\n';
    const std::string body = out.str();
    out << "checksum " << fnv1a_hex(body) << '\n';
    return out.str();
}

ExternalBaseline parse_baseline_text(const std::string &text) {
    std::vector<std::string> lines;
    {
        std::istringstream in(text);
        for (std::string line; std::getline(in, line);)
            lines.push_back(line);
    }
    while (!lines.empty() && lines.back().empty())
        lines.pop_back();
    if (lines.size() < 8 || lines.front() != kHeader)
        throw std::runtime_error("unrecognised external baseline header");

    std::string body;
    for (std::size_t i = 0; i + 1 < lines.size(); ++i)
        body += lines[i] + "\n";
    const auto last = split(lines.back(), ' ');
    if (last.size() != 2 || last[0] != "checksum")
        throw std::runtime_error("external baseline has no checksum line");
    if (fnv1a_hex(body) != last[1])
        throw std::runtime_error("external baseline checksum mismatch (file was edited or truncated)");

    ExternalBaseline b;
    b.checksum = last[1];
    int declared = -1;
    bool seen_created = false, seen_updated = false, seen_note = false;
    for (std::size_t i = 1; i + 1 < lines.size(); ++i) {
        const auto &line = lines[i];
        if (line.starts_with("holding|")) { // '|' separated, carries no space
            b.holdings.push_back(ExternalHolding::parse(line));
            continue;
        }
        const auto space = line.find(' ');
        if (space == std::string::npos)
            throw std::runtime_error("malformed baseline line: " + line);
        const std::string key = line.substr(0, space);
        const std::string value = line.substr(space + 1);
        if (key == "account-mask") {
            if (!b.account_mask.empty())
                throw std::runtime_error("duplicate account-mask record");
            b.account_mask = value;
        } else if (key == "account-fingerprint") {
            if (!b.account_fingerprint.empty())
                throw std::runtime_error("duplicate account-fingerprint record");
            b.account_fingerprint = value;
        } else if (key == "created") {
            if (seen_created)
                throw std::runtime_error("duplicate created record");
            seen_created = true;
            b.created_s = integer(value, "created");
        } else if (key == "updated") {
            if (seen_updated)
                throw std::runtime_error("duplicate updated record");
            seen_updated = true;
            b.updated_s = integer(value, "updated");
        } else if (key == "note") {
            if (seen_note)
                throw std::runtime_error("duplicate note record");
            seen_note = true;
            b.note = value;
        } else if (key == "holdings") {
            if (declared >= 0)
                throw std::runtime_error("duplicate holdings count");
            declared = static_cast<int>(integer(value, "holding count"));
        } else {
            throw std::runtime_error("unexpected baseline record: " + key);
        }
    }
    if (declared < 0 || static_cast<std::size_t>(declared) != b.holdings.size())
        throw std::runtime_error("baseline declares " + std::to_string(declared) + " holdings but contains " +
                                 std::to_string(b.holdings.size()));
    std::set<std::uint64_t> tickers;
    std::set<long> con_ids;
    for (const auto &h : b.holdings)
        if (!tickers.insert(h.ticker).second || !con_ids.insert(h.con_id).second)
            throw std::runtime_error("duplicate holding in baseline: " + h.symbol);
    return b;
}

ExternalBaseline load_baseline(const std::string &path, const std::string &account,
                               std::int64_t now_s, std::int64_t max_age_s) {
    std::ifstream in(path);
    if (!in)
        throw std::runtime_error("no external baseline at " + path +
                                 "; approve one with `paper_baseline --preview`, then `--approve`");
    std::stringstream buffer;
    buffer << in.rdbuf();
    ExternalBaseline b = parse_baseline_text(buffer.str());
    if (b.account_fingerprint != account_fingerprint(account))
        throw std::runtime_error("external baseline belongs to a different account (" + b.account_mask +
                                 "); refusing to apply it");
    if (b.updated_s <= 0 || b.created_s <= 0)
        throw std::runtime_error("baseline has no approval timestamp");
    if (max_age_s > 0 && now_s - b.updated_s > max_age_s)
        throw std::runtime_error("external baseline was approved " +
                                 std::to_string((now_s - b.updated_s) / 86400) +
                                 " days ago; re-verify the holdings and re-approve");
    return b;
}

void save_baseline(const std::string &path, ExternalBaseline baseline) {
    if (baseline.holdings.empty() && baseline.note.empty())
        throw std::invalid_argument("a baseline with no holdings needs a note explaining why");
    if (baseline.updated_s <= 0)
        throw std::invalid_argument("baseline needs an approval timestamp");
    if (baseline.created_s <= 0)
        baseline.created_s = baseline.updated_s; // first approval
    std::set<std::uint64_t> tickers;
    for (const auto &h : baseline.holdings)
        if (!tickers.insert(h.ticker).second)
            throw std::invalid_argument("duplicate holding for ticker " + std::to_string(h.ticker));
    const auto target = std::filesystem::path(path);
    std::filesystem::create_directories(target.parent_path());
    const auto temp = target.string() + ".tmp";
    const std::string text = baseline.render();
    {
        std::ofstream out(temp, std::ios::trunc | std::ios::binary);
        if (!out)
            throw std::runtime_error("cannot write " + temp);
        out << text;
        out.flush();
        if (!out)
            throw std::runtime_error("short write to " + temp);
        out.close();
    }
    const int fd = ::open(temp.c_str(), O_RDONLY);
    if (fd < 0)
        throw std::runtime_error("cannot reopen " + temp);
    ::fsync(fd);
    ::close(fd);
    std::filesystem::rename(temp, target);
    fsync_dir(target.parent_path());
}

} // namespace algo
