#include "Decimal.h"
#include "Execution.hpp"
#include "IbkrBroker.hpp"
#include "SmokeConfig.hpp"
#include <arpa/inet.h>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
using namespace algo;
namespace {
void require(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}
class MockTws {
    int server_{-1};
    std::atomic<int> client_{-1};
    std::thread worker_;
    std::string account_, currency_;
    bool complete_;
    int history_error_;
    static bool read_all(int fd, char *data, std::size_t size) {
        while (size) {
            const auto n = recv(fd, data, size, 0);
            if (n <= 0)
                return false;
            data += n;
            size -= static_cast<std::size_t>(n);
        }
        return true;
    }
    static bool write_all(int fd, const char *data, std::size_t size) {
        while (size) {
            const auto n = send(fd, data, size, MSG_NOSIGNAL);
            if (n <= 0)
                return false;
            data += n;
            size -= static_cast<std::size_t>(n);
        }
        return true;
    }
    static std::string frame(int fd) {
        std::uint32_t length;
        if (!read_all(fd, reinterpret_cast<char *>(&length), 4))
            return {};
        length = ntohl(length);
        if (!length || length > 100000)
            return {};
        std::string message(length, '\0');
        if (!read_all(fd, message.data(), length))
            return {};
        return message;
    }
    static bool send_frame(int fd, std::initializer_list<std::string> fields) {
        std::string body;
        for (const auto &f : fields) {
            body += f;
            body += '\0';
        }
        const auto size = htonl(static_cast<std::uint32_t>(body.size()));
        return write_all(fd, reinterpret_cast<const char *>(&size), 4) &&
               write_all(fd, body.data(), body.size());
    }
    void serve() {
        const int fd = accept(server_, nullptr, nullptr);
        client_ = fd;
        if (fd < 0)
            return;
        timeval timeout{3, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        char prefix[4];
        if (!read_all(fd, prefix, 4) || std::memcmp(prefix, "API\0", 4) != 0)
            return;
        if (frame(fd).empty())
            return;
        send_frame(fd, {"178", "20260101 00:00:00 UTC"});
        if (frame(fd).empty())
            return; // startApi from the real SDK.
        send_frame(fd, {"9", "1", "1000"});
        send_frame(fd, {"15", "1", account_});
        while (true) {
            const auto request = frame(fd);
            if (request.empty())
                return;
            std::vector<std::string> fields;
            for (std::size_t begin = 0, end; begin < request.size(); begin = end + 1) {
                end = request.find('\0', begin);
                if (end == std::string::npos) break;
                fields.push_back(request.substr(begin, end - begin));
            }
            const auto id = fields.at(0);
            if (id == "3")
                ++place_orders; // placeOrder: the one message these tests must never see unsolicited.
            if (id == "9") { // reqContractDetails version 8, request ID.
                const auto req = fields.at(2);
                send_frame(fd, {"10", req, "AAPL", "STK", "", "0", "", "SMART", "USD", "AAPL",
                    "NMS", "NMS", "265598", "0.01", "", "MKT,LMT", "SMART", "1", "0", "Apple", "NASDAQ",
                    "", "", "", "", "US/Eastern", "", "", "", "0", "0", "1", "", "", "", "", "COMMON", "1", "1", "1"});
                send_frame(fd, {"52", "1", req});
            }
            if (id == "20") { // reqHistoricalData: version omitted at server version 178.
                const auto req = fields.at(1);
                const auto trade = std::find(fields.begin(), fields.end(), "TRADES");
                if (trade != fields.end() && trade != fields.begin()) {
                    const auto &value = *(trade - 1);
                    last_history_rth.store(value == "1" ? 1 : value == "0" ? 0 : -1);
                }
                send_frame(fd, {"4", "2", req, "2188", "Up-to-the-second historical data requires additional subscription for the API.", ""});
                if (history_error_ == 1) {
                    send_frame(fd, {"4", "2", req, "162", "Historical data permission denied", ""});
                } else if (history_error_ == 0) {
                    send_frame(fd, {"17", req, "20260101", "20260102", "2",
                        "20260101", "100", "102", "99", "101", "1000", "100", "10",
                        "20260102", "101", "103", "100", "102", "1000", "101", "10"});
                }
            }
            if (id == "1") { // reqMktData
                const auto req = fields.at(2);
                send_frame(fd, {"4", "2", req, "10167", "Displaying delayed market data", ""});
                send_frame(fd, {"58", "1", req, "3"});
                send_frame(fd, {"1", "3", req, "66", "-1", "0", "0"});
                send_frame(fd, {"1", "3", req, "67", "101.25", "1", "0"});
                send_frame(fd, {"1", "3", req, "68", "101", "1", "0"});
            }
            if (id == "7") { // reqExecutions: [7, version, reqId, clientId, acct, ...]
                ++exec_requests;
                const auto req = fields.at(2);
                if (send_execution) {
                    // Server version 178 carries no message-version field here, so the
                    // frame starts at reqId (see EDecoder::processExecutionDetailsMsg).
                    send_frame(fd, {"11", req, "1", "265598", "AAPL", "STK", "", "0", "",
                        "", "SMART", "USD", "AAPL", "NMS", "0001.01", "20261201 14:30:00", account_,
                        "ISLAND", "BOT", "1", "100.25", "55501", "17", "0", "1", "100.25",
                        "smoke-key-1", "", "0", "1", "0", "0"});
                    send_frame(fd, {"59", "1", "0001.01", "1.25", currency_, "0", "0", "0"});
                }
                send_frame(fd, {"55", "1", req});
            }
            if (id == "61")
                send_frame(fd, {"62", "1"}); // positionEnd
            if (id == "16")
                send_frame(fd, {"53", "1"}); // openOrderEnd
            if (id == "62") {
                send_frame(fd, {"63", "1", "1", account_, "TotalCashValue", "12345.50", currency_});
                if (complete_)
                    send_frame(fd, {"64", "1", "1"});
            }
        }
    }

  public:
    std::atomic<int> last_history_rth{-1};
    std::atomic<int> place_orders{0};
    bool send_execution{}; // answer reqExecutions with one fill (recovery path)
    std::atomic<int> exec_requests{0};
    int port{};
    MockTws(std::string account = "DU_TEST", std::string currency = "USD", bool complete = true, int history_error = 0)
        : account_(std::move(account)), currency_(std::move(currency)), complete_(complete), history_error_(history_error) {
        server_ = socket(AF_INET, SOCK_STREAM, 0);
        require(server_ >= 0, "socket failed");
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        require(bind(server_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0, "bind failed");
        socklen_t size = sizeof(addr);
        require(getsockname(server_, reinterpret_cast<sockaddr *>(&addr), &size) == 0, "getsockname failed");
        port = ntohs(addr.sin_port);
        require(listen(server_, 1) == 0, "listen failed");
        worker_ = std::thread([this] { serve(); });
    }
    ~MockTws() {
        if (client_ >= 0)
            shutdown(client_, SHUT_RDWR);
        shutdown(server_, SHUT_RDWR);
        if (worker_.joinable())
            worker_.join();
        if (client_ >= 0)
            close(client_);
        close(server_);
    }
};
} // namespace
int main() {
    try {
        require(std::abs(DecimalFunctions::decimalToDouble(DecimalFunctions::doubleToDecimal(0.001)) -
                         0.001) < 1e-12,
                "decimal ABI roundtrip");
        {
            MockTws server;
            IbkrBroker broker({"127.0.0.1", server.port, 17, "DU_TEST", true, "USD", 2, 30});
            bool snapshot = false;
            BrokerCallbacks cb;
            cb.on_snapshot = [&](const auto &s) {
                require(s.complete, "snapshot incomplete");
                require(std::abs(s.cash - 12345.50) < 1e-9, "cash decode");
                require(s.account == "DU_TEST", "account identity");
                snapshot = true;
            };
            broker.set_callbacks(cb);
            broker.connect();
            require(!broker.ready(), "socket handshake must not imply readiness");
            broker.request_snapshot();
            require(snapshot && broker.ready(), "snapshot end-marker gating");
            bool denied = false;
            try {
                broker.submit({});
            } catch (const std::exception &) {
                denied = true;
            }
            require(denied, "read-only submission must fail");
            broker.disconnect();
            require(!broker.ready(), "disconnect readiness");
        }
        {
            IbkrBroker writable({"127.0.0.1", 4002, 17, "DU_TEST", false, "USD", 1, 30});
            bool denied = false;
            try { writable.quote(1, 3); }
            catch (const std::runtime_error &) { denied = true; }
            require(denied, "diagnostic quotes must reject an order-enabled adapter before network access");
        }
        {
            // The armed smoke configuration must be able to price the order it is about to
            // send, and must not send one to find out. The regression this pins: arming
            // clears read_only while allow_quotes stayed false, so quote() refused and
            // every armed run failed its own price gate before reaching the broker.
            MockTws server;
            const auto preview = paper_smoke_config("127.0.0.1", server.port, 17, "DU_TEST", false, "USD", 2);
            require(preview.read_only && preview.allow_quotes, "preview config must stay read-only");
            auto config = paper_smoke_config("127.0.0.1", server.port, 17, "DU_TEST", true, "USD", 2);
            require(!config.read_only && config.allow_quotes,
                    "an armed smoke session must keep the write gate open and ask for quotes explicitly");
            require(!IbkrConfig{}.allow_quotes,
                    "allow_quotes must stay off by default; only the smoke tool lifts it");

            IbkrBroker broker(config);
            Instrument i;
            i.ticker = 1;
            i.symbol = "AAPL";
            i.con_id = 265598;
            broker.add_instrument(i);
            broker.connect();
            broker.request_snapshot();
            require(broker.ready(), "armed session must synchronise a snapshot");
            const auto quote = broker.quote(1, 3);
            require(quote.market_data_type == 3 && quote.ask && *quote.ask == 101.25,
                    "an armed session must obtain a delayed price for its own order");

            const auto now = static_cast<std::int64_t>(std::time(nullptr));
            const auto journal_path = (std::filesystem::temp_directory_path() /
                                       ("smoke-config-" + std::to_string(::getpid()) + ".journal")).string();
            ExecLimits limits;
            limits.allowed_accounts = {"DU_TEST"};
            limits.max_order_notional = 20000;
            limits.max_outstanding_orders = 1;
            limits.max_account_gross_notional = 50000;
            EventJournal journal(journal_path);
            ExecutionEngine engine(broker, journal, limits, "DU_TEST");
            engine.open();
            BrokerSnapshot snap;
            snap.account = "DU_TEST";
            snap.currency = "USD";
            snap.cash = 12345.50;
            snap.executions_complete = true;
            snap.complete = true;
            engine.reconcile(snap, now);

            Order intent;
            intent.ticker = 1;
            intent.side = Side::Buy;
            intent.type = OrderType::Limit;
            intent.limit_price = 95.0;
            intent.quantity = 1;
            intent.multiplier = 1;
            intent.client_key = "smoke-config-test";

            const auto permitted = engine.check(intent, PriceMark{*quote.ask, PriceSource::Delayed, now}, now);
            require(permitted.allowed && permitted.price_source == PriceSource::Delayed,
                    "a fresh delayed quote must pass the price gate");
            require(engine.check(intent, PriceMark{0, PriceSource::Missing, now}, now).reason ==
                        "no usable market price",
                    "a missing quote must still block submission");
            require(!engine.check(intent, PriceMark{*quote.ask, PriceSource::Delayed, now - 3600}, now).allowed,
                    "a stale delayed quote must still block submission");
            require(!engine.check(intent, PriceMark{*quote.ask, PriceSource::Close, now}, now).allowed,
                    "a daily close must not price a new order");
            require(server.place_orders.load() == 0, "pricing must never send an order");
            broker.disconnect();
            std::filesystem::remove(journal_path);
        }
        {
            // Recovery: a fill that happened while the process was down. The snapshot must
            // carry the broker's execution history, keyed by the durable orderRef, or the
            // engine has no way to book it.
            MockTws server;
            server.send_execution = true;
            auto config = paper_smoke_config("127.0.0.1", server.port, 17, "DU_TEST", true, "USD", 2);
            IbkrBroker broker(config);
            Instrument i;
            i.ticker = 1;
            i.symbol = "AAPL";
            i.con_id = 265598;
            broker.add_instrument(i);
            BrokerSnapshot got;
            std::vector<Commission> commissions;
            BrokerCallbacks cb;
            cb.on_snapshot = [&](const auto &s) { got = s; };
            cb.on_commission = [&](const auto &c) { commissions.push_back(c); };
            broker.set_callbacks(cb);
            broker.connect();
            broker.request_snapshot();
            require(got.complete && got.executions_complete,
                    "a snapshot is only usable with a completed execution history");
            require(server.exec_requests.load() > 0, "reqExecutions reached the gateway");
            require(got.executions.size() == 1, "the broker execution is carried in the snapshot");
            const auto &f = got.executions.front();
            require(f.execution_id == "0001.01" && f.client_key == "smoke-key-1",
                    "execution id and durable orderRef are decoded");
            require(f.order_id == 1 && f.ticker == 1 && std::abs(f.quantity - 1) < 1e-9 &&
                        std::abs(f.price - 100.25) < 1e-9 && f.side == Side::Buy,
                    "execution quantity, price, side and contract are decoded");
            require(commissions.size() == 1 && commissions.front().execution_id == "0001.01" &&
                        std::abs(commissions.front().amount - 1.25) < 1e-9,
                    "the commission that travels with the execution is reported");
            require(server.place_orders.load() == 0, "requesting executions must not place an order");
            broker.disconnect();
        }
        for (int permission_error : {0, 1, 2}) {
            MockTws server("DU_TEST", "USD", true, permission_error);
            IbkrBroker broker({"127.0.0.1", server.port, 17, "DU_TEST", true, "USD", 1, 30});
            Instrument i;
            i.ticker = 1;
            i.symbol = "AAPL";
            i.con_id = 265598;
            broker.add_instrument(i);
            int notices = 0;
            BrokerCallbacks cb;
            cb.on_notice = [&](const auto &) { ++notices; };
            broker.set_callbacks(cb);
            broker.connect();
            broker.request_snapshot();
            bool failed = false;
            try {
                const auto bars = broker.historical_bars(1, "2 D", "1 day");
                require(bars.size() == 2 && bars[0].close == 101 && bars[1].date == "2026-01-02",
                        "2188 advisory must not discard historical bars");
            } catch (const std::runtime_error &) { failed = true; }
            require(failed == (permission_error != 0), "real errors/missing end marker must remain fatal");
            require(notices == 1, "2188 must be delivered as notice");
            if (!permission_error) {
                require(server.last_history_rth.load() == 1, "default history must send useRTH=1");
                const auto extended = broker.historical_bars(1, "2 D", "1 day", "", false);
                require(extended.size() == 2 && server.last_history_rth.load() == 0,
                        "extended history must send useRTH=0");
                const auto q = broker.quote(1, 3);
                require(q.market_data_type == 3 && !q.bid && q.ask == 101.25 && q.last == 101,
                        "delayed quote fields/type and unavailable-price filtering");
                require(notices == 3, "delayed subscription notice must remain visible");
            }
            broker.disconnect();
        }
        for (int scenario = 0; scenario < 3; ++scenario) {
            MockTws server(scenario == 0 ? "DU_OTHER" : "DU_TEST", scenario == 1 ? "EUR" : "USD",
                           scenario != 2);
            IbkrBroker broker({"127.0.0.1", server.port, 17, "DU_TEST", true, "USD", 1, 30});
            bool failed = false;
            try {
                broker.connect();
                broker.request_snapshot();
            } catch (const std::exception &) {
                failed = true;
            }
            require(failed, "wrong account/currency or missing end-marker must fail");
            require(!broker.ready(), "failed synchronization cannot enable trading");
            broker.disconnect();
        }
        std::cout << "IBKR real-SDK loopback tests passed: handshake, account/currency verification, "
                     "snapshot end markers, timeout, read-only gate, disconnect, decimal ABI, historical advisory/errors and delayed quotes\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "IBKR test failed: " << e.what() << '\n';
        return 1;
    }
}
