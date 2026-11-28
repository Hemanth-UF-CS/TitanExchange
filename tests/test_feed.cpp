#include <doctest/doctest.h>

#include "engine_fixture.hpp"
#include "titan/networking/md_feed.hpp"
#include "titan/networking/protocol.hpp"

using namespace titan;
using namespace titan::net;
using namespace titan::test;

namespace {

struct Harness {
    EngineConfig cfg = small_config(3, 6);
    FlatEngine engine{cfg};
    sim::Workload work;
    MdPublisher pub;
    FeedClient client;
    LossyLink link;
    LossyLink recovery_link;  // requests can be lost too

    Harness(LossyLink::Config lc, std::size_t history, std::uint64_t seed, std::uint32_t grace = 2)
        : work([&] {
              sim::WorkloadConfig w;
              w.seed = seed;
              w.symbols = 3;
              w.clients = 6;
              w.target_open = 200;
              return w;
          }()),
          pub(0xfeed, 3, 1U << 14, history),
          client({3, 1U << 14, 4096, grace}),
          link(lc),
          recovery_link({lc.seed + 1, lc.drop_pct, 0, 0, 1}) {}

    void ship(std::span<const std::byte> p) {
        if (p.empty()) return;
        link.send(p, [&](std::span<const std::byte> q) { client.on_packet(q); });
        service();
    }
    void service() {
        for (int i = 0; i < 4; ++i) {
            const auto req = client.take_request();
            if (!req) return;
            bool answered = false;
            const std::byte token{};
            recovery_link.send(std::span(&token, 1), [&](auto) {
                client.on_reply(pub.answer(*req));
                answered = true;
            });
            if (!answered) client.retry();
        }
    }
    void run(int commands) {
        Collect out;
        for (int i = 0; i < commands; ++i) {
            out.events.clear();
            engine.process(work.next(), out);
            for (const Event& e : out.events) {
                work.on_event(e);
                pub.publish(e);
                if (pub.packet_ready()) ship(pub.flush());
            }
            if (i % 5 == 0) ship(pub.flush());
        }
        ship(pub.flush());
    }
    void settle() {
        for (int i = 0; i < 200 && (client.state() != FeedClient::State::Live ||
                                    client.next_seq() != pub.next_seq());
             ++i) {
            ship(pub.heartbeat());
        }
    }
};

}  // namespace

TEST_CASE("lossless feed mirrors the engine") {
    Harness h({1, 0, 0, 0, 1}, 1024, 1);
    h.run(20'000);
    CHECK(h.client.state() == FeedClient::State::Live);
    CHECK(h.client.books().hash() == visible_hash(h.engine));
    CHECK(h.pub.books().hash() == visible_hash(h.engine));
    CHECK(h.client.stats().gaps == 0);
    CHECK(h.client.stats().snapshots == 1);
}

TEST_CASE("feed converges under loss, duplication and reordering") {
    std::uint64_t retransmits = 0;
    std::uint64_t snapshots = 0;
    for (std::uint64_t seed = 1; seed <= 25; ++seed) {
        for (const std::size_t history : {16, 256, 8192}) {
            CAPTURE(seed);
            CAPTURE(history);
            Rng rng(seed);
            Harness h({seed, rng.below(30), rng.below(20), rng.below(40), 1 + rng.below(20)},
                      history, seed, rng.below(5));
            h.run(3'000);
            h.settle();
            REQUIRE(h.client.state() == FeedClient::State::Live);
            REQUIRE(h.client.next_seq() == h.pub.next_seq());
            REQUIRE(h.client.books().hash() == visible_hash(h.engine));
            REQUIRE(h.client.stats().inconsistent == 0);
            retransmits += h.client.stats().retransmits;
            snapshots += h.client.stats().snapshots;
        }
    }
    CHECK(retransmits > 100);
    CHECK(snapshots > 75);  // more than the one each run starts with
}

TEST_CASE("pure reordering inside the grace window needs no recovery traffic") {
    Harness h({3, 0, 10, 30, 2}, 4096, 3, 4);
    h.run(5'000);
    h.settle();
    CHECK(h.client.books().hash() == visible_hash(h.engine));
    CHECK(h.client.stats().buffered > 0);
    CHECK(h.client.stats().duplicates > 0);
    CHECK(h.client.stats().retransmits == 0);
    CHECK(h.client.stats().snapshots == 1);
}

TEST_CASE("heartbeat exposes a lost tail") {
    Harness h({1, 0, 0, 0, 1}, 1024, 1, 0);
    h.run(100);
    Collect out;
    h.engine.process(new_order(0, Side::Buy, 900'000, 7), out);
    for (const Event& e : out.events) h.pub.publish(e);
    (void)h.pub.flush();  // never sent
    CHECK(h.client.state() == FeedClient::State::Live);
    CHECK(h.client.next_seq() < h.pub.next_seq());
    h.settle();
    CHECK(h.client.books().hash() == visible_hash(h.engine));
}

TEST_CASE("publisher restart forces a resync") {
    Harness h({1, 0, 0, 0, 1}, 1024, 1);
    h.run(2'000);
    MdPublisher second(0xbeef, 3, 1U << 14, 1024);
    second.seed(h.pub.books().snapshot());
    h.client.on_packet(second.heartbeat());
    CHECK(h.client.state() == FeedClient::State::NeedSnapshot);
    const auto req = h.client.take_request();
    REQUIRE(req);
    h.client.on_reply(h.pub.answer(*req));  // stale incarnation, ignored
    CHECK(h.client.state() == FeedClient::State::NeedSnapshot);
    h.client.on_reply(second.answer(*req));
    CHECK(h.client.state() == FeedClient::State::Live);
    CHECK(h.client.books().hash() == visible_hash(h.engine));
}

TEST_CASE("feed client survives garbage") {
    Harness h({1, 0, 0, 0, 1}, 1024, 1);
    h.run(500);
    Rng rng(9);
    for (int i = 0; i < 20'000; ++i) {
        std::vector<std::byte> p(rng.below(200));
        for (auto& b : p) b = static_cast<std::byte>(rng.next());
        if (p.size() > 2 && rng.chance(50)) store_le(p.data(), kMdMagic);
        h.client.on_packet(p);
    }
    CHECK(h.client.stats().malformed > 0);
    // A forged packet with the right session and a wrong body must not go unnoticed for good.
    std::vector<std::byte> forged(kMdHeaderSize + kMdMessageSize);
    store_header(forged.data(), {0xfeed, h.client.next_seq(), 1});
    store_message(forged.data() + kMdHeaderSize,
                  {OrderId{~0ULL}, Price{1}, 1, SymbolId{0}, MdKind::Delete, Side::Buy});
    h.client.on_packet(forged);
    CHECK(h.client.stats().inconsistent == 1);
    CHECK(h.client.state() == FeedClient::State::NeedSnapshot);
}

TEST_CASE("order entry codec round trips") {
    Rng rng(4);
    std::byte buf[kMaxFrame + kFrameHeader];
    const auto body_of = [&](std::size_t n) {
        std::span<const std::byte> body;
        std::size_t used = 0;
        REQUIRE(split(std::span(buf, n), body, used) == FrameState::Complete);
        REQUIRE(used == n);
        for (std::size_t cut = 0; cut < n; ++cut) {
            std::span<const std::byte> b;
            std::size_t u = 0;
            CHECK(split(std::span(buf, cut), b, u) == FrameState::NeedMore);
        }
        for (std::size_t cut = 0; cut < body.size(); ++cut) CHECK_FALSE(decode(body.first(cut)));
        return body;
    };
    for (int i = 0; i < 200; ++i) {
        OrderRequest r;
        r.cmd.kind = static_cast<CommandKind>(1 + rng.below(3));
        r.cmd.token = rng.next();
        r.cmd.symbol = SymbolId{static_cast<std::uint16_t>(rng.next())};
        r.cmd.price = Price{static_cast<std::int32_t>(rng.next())};
        r.cmd.qty = static_cast<Qty>(rng.next());
        r.cmd.order = OrderId{rng.next()};
        r.cmd.side = static_cast<Side>(rng.below(256));
        const auto m = decode(body_of(encode(buf, r)));
        REQUIRE(m);
        const Command& c = std::get<OrderRequest>(*m).cmd;
        CHECK(c.kind == r.cmd.kind);
        CHECK(c.token == r.cmd.token);
        CHECK(c.symbol == r.cmd.symbol);
        if (c.kind != CommandKind::Cancel) {
            CHECK(c.price == r.cmd.price);
            CHECK(c.qty == r.cmd.qty);
        }
        if (c.kind != CommandKind::New) CHECK(c.order == r.cmd.order);
        if (c.kind == CommandKind::New) CHECK(c.side == r.cmd.side);

        Report rep;
        rep.seq = rng.next();
        rep.token = rng.next();
        rep.order = OrderId{rng.next()};
        rep.price = Price{-5};
        rep.qty = 7;
        rep.leaves = 9;
        rep.symbol = SymbolId{3};
        rep.kind = EventKind::Executed;
        rep.side = Side::Sell;
        rep.reason = Reason::SelfTrade;
        rep.kept = 1;
        const auto rm = decode(body_of(encode(buf, rep)));
        REQUIRE(rm);
        CHECK(std::get<Report>(*rm) == rep);
    }
    const auto login = decode(body_of(encode(buf, Login{3, ClientId{77}})));
    CHECK(std::get<Login>(*login).client == ClientId{77});
    CHECK(std::holds_alternative<Heartbeat>(*decode(body_of(encode(buf, Heartbeat{})))));
    CHECK(std::holds_alternative<LoginAck>(*decode(body_of(encode(buf, LoginAck{})))));
    const std::byte zero[4]{};
    std::span<const std::byte> b;
    std::size_t u = 0;
    CHECK(split(zero, b, u) == FrameState::Invalid);
    const std::byte huge[4]{std::byte{0xff}, std::byte{0xff}};
    CHECK(split(huge, b, u) == FrameState::Invalid);
}
