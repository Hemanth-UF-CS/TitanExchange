#include <doctest/doctest.h>
#include <poll.h>

#include <chrono>
#include <map>
#include <thread>

#include "engine_fixture.hpp"
#include "titan/networking/client.hpp"
#include "titan/networking/md_feed.hpp"
#include "titan/networking/server.hpp"

using namespace titan;
using namespace titan::net;
using namespace titan::test;
using namespace std::chrono_literals;

namespace {

template <class F>
bool eventually(F&& f, std::chrono::milliseconds limit = 10s) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (f()) return true;
        std::this_thread::sleep_for(1ms);
    }
    return f();
}

Command order(Side s, std::int32_t px, Qty q, std::uint64_t token = 0) {
    Command c = new_order(0, s, px, q);
    c.token = token;
    return c;
}

// Subscriber on its own thread: UDP in, recovery over TCP.
class Subscriber {
  public:
    explicit Subscriber(std::uint32_t symbols)
        : udp_(udp_bind(0)), client_({symbols, 1U << 16, 1U << 14, 2}) {}
    ~Subscriber() { stop(); }
    [[nodiscard]] std::uint16_t port() const { return local_port(udp_); }
    void start(std::uint16_t recovery_port) {
        recovery_ = tcp_connect(recovery_port);
        thread_ = std::thread([this] { run(); });
    }
    void stop() {
        if (!thread_.joinable()) return;
        stop_ = true;
        thread_.join();
    }
    FeedClient& feed() { return client_; }  // after stop()
    SeqNo seen() const { return seen_; }

  private:
    void run() {
        std::vector<std::byte> buf(2048);
        while (!stop_) {
            pollfd p{udp_.get(), POLLIN, 0};
            if (::poll(&p, 1, 20) > 0) {
                const IoResult r = read_some(udp_.get(), buf);
                if (r.status == IoStatus::Ok) client_.on_packet(std::span(buf).first(r.bytes));
            }
            while (const auto req = client_.take_request()) {
                const auto reply = request_recovery(recovery_, *req);
                if (!reply) return;
                client_.on_reply(*reply);
            }
            if (client_.state() == FeedClient::State::Live) seen_ = client_.next_seq();
        }
    }
    Fd udp_;
    Fd recovery_;
    FeedClient client_;
    std::atomic<bool> stop_{false};
    std::atomic<SeqNo> seen_{0};
    std::thread thread_;
};

}  // namespace

TEST_CASE("login rules") {
    FlatEngine engine(small_config());
    ExchangeServer server(engine, nullptr, {});
    server.start();
    OrderClient a(server.order_port());
    CHECK(a.login(ClientId{99}) == LoginStatus::UnknownClient);
    CHECK(a.login(ClientId{1}) == LoginStatus::Ok);
    {
        OrderClient b(server.order_port());
        CHECK(b.login(ClientId{1}) == LoginStatus::AlreadyOn);
    }
    OrderClient c(server.order_port());
    CHECK(c.send(order(Side::Buy, 1'000'000, 1)));  // before login
    CHECK_FALSE(c.receive());
    CHECK(c.closed());
}

TEST_CASE("orders trade over TCP and each side sees only its own view") {
    for (const bool busy : {false, true}) {
        CAPTURE(busy);
        FlatEngine engine(small_config());
        ServerConfig sc;
        sc.busy_poll = busy;
        ExchangeServer server(engine, nullptr, sc);
        server.start();
        OrderClient maker(server.order_port());
        OrderClient taker(server.order_port());
        REQUIRE(maker.login(ClientId{0}) == LoginStatus::Ok);
        REQUIRE(taker.login(ClientId{1}) == LoginStatus::Ok);

        REQUIRE(maker.send(order(Side::Sell, 1'000'000, 10, 111)));
        auto r = maker.report();
        REQUIRE(r);
        CHECK(r->kind == EventKind::Accepted);
        CHECK(r->token == 111);
        const OrderId maker_id = r->order;
        CHECK(maker.report()->kind == EventKind::Rested);

        REQUIRE(taker.send(order(Side::Buy, 1'000'000, 4, 222)));
        r = taker.report();
        CHECK(r->kind == EventKind::Accepted);
        const OrderId taker_id = r->order;
        r = taker.report();
        CHECK(r->kind == EventKind::Executed);
        CHECK(r->order == taker_id);
        CHECK(r->side == Side::Buy);
        CHECK(r->leaves == 0);
        r = maker.report();
        CHECK(r->kind == EventKind::Executed);
        CHECK(r->order == maker_id);
        CHECK(r->leaves == 6);
        CHECK(r->token == 0);  // the aggressor's token stays private

        Command c = cancel(0, raw(maker_id));
        c.token = 333;
        REQUIRE(taker.send(c));  // server stamps the session's client id
        CHECK(taker.report()->reason == Reason::NotOwner);
        REQUIRE(maker.send(c));
        r = maker.report();
        CHECK(r->kind == EventKind::Canceled);
        CHECK(r->token == 333);

        Command halt;
        halt.kind = CommandKind::SetState;
        halt.arg = raw(TradingState::Halted);
        server.submit_admin(halt);
        CHECK(eventually([&] { return server.stats().commands.load() == 5; }));
        REQUIRE(maker.send(order(Side::Sell, 1'000'000, 1)));
        while ((r = maker.report()) && r->kind == EventKind::StateChanged) {
        }
        CHECK(r->reason == Reason::NotTrading);
        server.stop();
        CHECK(engine.open_orders() == 0);
    }
}

TEST_CASE("bytes may arrive one at a time") {
    FlatEngine engine(small_config());
    ExchangeServer server(engine, nullptr, {});
    server.start();
    OrderClient c(server.order_port());
    REQUIRE(c.login(ClientId{0}) == LoginStatus::Ok);
    std::byte buf[kMaxFrame + kFrameHeader];
    for (int i = 0; i < 3; ++i) {
        const std::size_t n = encode(buf, OrderRequest{order(Side::Buy, 900'000, 1)});
        for (std::size_t k = 0; k < n; ++k) REQUIRE(c.send_raw(std::span(buf + k, 1)));
    }
    for (int i = 0; i < 6; ++i) CHECK(c.report());
}

TEST_CASE("malformed input disconnects that client only") {
    FlatEngine engine(small_config());
    ExchangeServer server(engine, nullptr, {});
    server.start();
    OrderClient good(server.order_port());
    REQUIRE(good.login(ClientId{0}) == LoginStatus::Ok);
    Rng rng(5);
    for (int i = 0; i < 50; ++i) {
        OrderClient bad(server.order_port());
        if (rng.chance(50)) REQUIRE(bad.login(ClientId{1}) == LoginStatus::Ok);
        std::vector<std::byte> junk(8 + rng.below(400));
        for (auto& b : junk) b = static_cast<std::byte>(rng.next());
        junk[0] = std::byte{0xff};  // length above the maximum
        junk[1] = std::byte{0xff};
        (void)bad.send_raw(junk);
        while (bad.receive()) {
        }
        CHECK(bad.closed());
    }
    REQUIRE(good.send(order(Side::Buy, 900'000, 1)));
    CHECK(good.report());
}

TEST_CASE("a client that never reads is dropped, others keep trading") {
    FlatEngine engine(small_config());
    ServerConfig sc;
    sc.max_send_buffer = 64 * 1024;
    sc.inbound_capacity = 64;  // also exercises inbound backpressure
    ExchangeServer server(engine, nullptr, sc);
    server.start();
    OrderClient good(server.order_port());
    REQUIRE(good.login(ClientId{0}) == LoginStatus::Ok);
    {
        OrderClient slow(server.order_port());
        REQUIRE(slow.login(ClientId{1}) == LoginStatus::Ok);
        // Every request is rejected, so state stays small while reports pile up unread.
        const Command c = cancel(1, 12345);
        std::byte one[kMaxFrame + kFrameHeader];
        const std::size_t n = encode(one, OrderRequest{c});
        std::vector<std::byte> burst;
        for (int i = 0; i < 500; ++i) burst.insert(burst.end(), one, one + n);
        bool alive = true;
        for (int i = 0; i < 2'000 && alive; ++i) {
            alive = slow.send_raw(burst) && server.stats().slow_disconnects.load() == 0;
        }
        CHECK(eventually([&] { return server.stats().slow_disconnects.load() == 1; }));
    }
    REQUIRE(good.send(order(Side::Buy, 900'000, 1)));
    auto r = good.report(5000);
    REQUIRE(r);
    CHECK(r->kind == EventKind::Accepted);
    CHECK(server.stats().inbound_full.load() > 0);
}

TEST_CASE("market data over UDP converges with the engine despite dropped packets") {
    for (const std::uint32_t drop_every : {0U, 3U}) {
        CAPTURE(drop_every);
        FlatEngine engine(small_config(2, 4));
        Subscriber sub(2);
        ServerConfig sc;
        sc.md_port = sub.port();
        sc.md_drop_every = drop_every;
        sc.md_history = 512;  // small, so some gaps need a snapshot
        ExchangeServer server(engine, nullptr, sc);
        server.start();
        sub.start(server.recovery_port());

        std::vector<std::unique_ptr<OrderClient>> clients;
        for (std::uint32_t i = 0; i < 4; ++i) {
            clients.push_back(std::make_unique<OrderClient>(server.order_port()));
            REQUIRE(clients.back()->login(ClientId{i}) == LoginStatus::Ok);
        }
        std::vector<std::thread> threads;
        std::atomic<std::uint64_t> sent{0};
        for (std::uint32_t i = 0; i < 4; ++i) {
            threads.emplace_back([&, i] {
                Rng rng(i + 1);
                OrderClient& c = *clients[i];
                std::vector<OrderId> mine;
                for (int k = 0; k < 1'500; ++k) {
                    Command cmd;
                    if (!mine.empty() && rng.chance(40)) {
                        const std::size_t j = rng.below(static_cast<std::uint32_t>(mine.size()));
                        cmd = rng.chance(50) ? cancel(i, raw(mine[j]))
                                             : replace(i, raw(mine[j]),
                                                       1'000'000 + 100 * (int(rng.below(21)) - 10),
                                                       1 + rng.below(50));
                        mine.erase(mine.begin() + static_cast<long>(j));
                    } else {
                        cmd = order(rng.chance(50) ? Side::Buy : Side::Sell,
                                    1'000'000 + 100 * (int(rng.below(21)) - 10), 1 + rng.below(50));
                    }
                    if (!c.send(cmd)) return;
                    ++sent;
                    while (const auto r = c.report(0)) {
                        if (r->kind == EventKind::Rested) mine.push_back(r->order);
                    }
                }
            });
        }
        for (auto& t : threads) t.join();
        CHECK(eventually([&] { return server.stats().commands.load() == sent.load(); }));
        // Keep draining client sockets is not needed any more; wait for the feed to catch up.
        SeqNo last = 0;
        CHECK(eventually([&] {
            const SeqNo now = sub.seen();
            std::this_thread::sleep_for(150ms);  // three heartbeats
            const bool stable = now != 0 && now == last;
            last = now;
            return stable;
        }));
        sub.stop();
        server.stop();
        CHECK(sub.feed().state() == FeedClient::State::Live);
        CHECK(sub.feed().books().hash() == visible_hash(engine));
        CHECK(sub.feed().stats().inconsistent == 0);
        if (drop_every != 0) CHECK(sub.feed().stats().gaps > 0);
    }
}
