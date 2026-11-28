#include <doctest/doctest.h>
#include <fcntl.h>
#include <unistd.h>

#include <cstring>
#include <initializer_list>
#include <set>
#include <thread>
#include <vector>

#include "alloc_hook.hpp"
#include "titan/core/rng.hpp"
#include "titan/marketdata/itch/book_builder.hpp"
#include "titan/marketdata/itch/framing.hpp"
#include "titan/marketdata/itch/generator.hpp"
#include "titan/marketdata/itch/reference_builder.hpp"

using namespace titan;
using namespace titan::itch;

namespace {

std::vector<std::byte> bytes(std::initializer_list<int> v) {
    std::vector<std::byte> out;
    for (const int x : v) out.push_back(static_cast<std::byte>(x));
    return out;
}
Stock stock(const char* s) {
    Stock out;
    out.fill(' ');
    std::memcpy(out.data(), s, std::strlen(s));
    return out;
}

template <class M>
struct Capture : IgnoreAll {
    using IgnoreAll::on;
    M got{};
    int n{0};
    void on(const M& m) {
        got = m;
        ++n;
    }
};

template <class M>
std::vector<std::byte> encoded(const M& m) {
    std::vector<std::byte> out(M::kSize);
    write_message(out.data(), m);
    return out;
}

std::vector<std::byte> day(const GeneratorConfig& cfg) {
    Generator g(cfg);
    std::vector<std::byte> out;
    while (g.step(out)) {
    }
    return out;
}

template <class Builder>
std::uint64_t feed(std::span<const std::byte> data, Builder& b) {
    FrameView frames(data);
    std::span<const std::byte> msg;
    std::uint64_t bad = 0;
    while (frames.next(msg) == FrameStatus::Message) bad += decode(msg, b) != DecodeStatus::Ok;
    return bad;
}

Header at(std::uint16_t locate, std::uint64_t ts = 1) {
    return {locate, 0, ts};
}

AddOrder add(OrderRef ref, char side, std::uint32_t shares, std::uint32_t price,
             std::uint16_t locate = 1) {
    AddOrder m;
    m.h = at(locate);
    m.ref = ref;
    m.side = side;
    m.shares = shares;
    m.stock = stock("ZQAA");
    m.price = price;
    return m;
}

}  // namespace

// The byte strings below are assembled by hand from the offset tables in the specification, so
// they fail if the field map is wrong even though encode and decode share that map.
TEST_CASE("golden: add order") {
    const auto msg = bytes({'A',                                            // 0 type
                            0x12, 0x34,                                     // 1 locate
                            0x00, 0x02,                                     // 3 tracking
                            0x1f, 0x1a, 0xce, 0xd9, 0x60, 0x01,             // 5 timestamp
                            0,    0,    0,    1,    0,    0,    0,   0x2a,  // 11 ref
                            'S',                                            // 19 side
                            0,    0,    1,    0x2c,                         // 20 shares
                            'Z',  'Q',  'A',  'A',  ' ',  ' ',  ' ', ' ',   // 24 stock
                            0x00, 0x0f, 0x42, 0x40});                       // 32 price
    Capture<AddOrder> c;
    REQUIRE(decode(msg, c) == DecodeStatus::Ok);
    CHECK(c.got.h.locate == 0x1234);
    CHECK(c.got.h.tracking == 2);
    CHECK(c.got.h.timestamp == 0x1f1aced96001ULL);
    CHECK(c.got.ref == 0x1'0000'002aULL);
    CHECK(c.got.side == 'S');
    CHECK(c.got.shares == 300);
    CHECK(trimmed(c.got.stock) == "ZQAA");
    CHECK(c.got.price == 1'000'000);
    CHECK(encoded(c.got) == msg);
}

TEST_CASE("golden: executed with price") {
    const auto msg = bytes({'C', 0, 7,    0,   0, 0, 0, 0, 0, 0, 9,  // header, ts = 9
                            0,   0, 0,    0,   0, 0, 0, 5,           // 11 ref
                            0,   0, 0,    100,                       // 19 shares
                            0,   0, 0,    0,   0, 0, 1, 1,           // 23 match
                            'N',                                     // 31 printable
                            0,   0, 0x27, 0x10});                    // 32 price
    Capture<OrderExecutedPrice> c;
    REQUIRE(decode(msg, c) == DecodeStatus::Ok);
    CHECK(c.got.ref == 5);
    CHECK(c.got.shares == 100);
    CHECK(c.got.match == 257);
    CHECK(c.got.printable == 'N');
    CHECK(c.got.price == 10'000);
}

TEST_CASE("golden: replace") {
    const auto msg =
        bytes({'U', 0, 1,    0,   0, 0, 0, 0,  0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 10,  // 11 original ref
               0,   0, 0,    0,   0, 0, 0, 11,                                    // 19 new ref
               0,   0, 0,    200,                                                 // 27 shares
               0,   0, 0x4e, 0x20});                                              // 31 price
    Capture<OrderReplace> c;
    REQUIRE(decode(msg, c) == DecodeStatus::Ok);
    CHECK(c.got.ref == 10);
    CHECK(c.got.new_ref == 11);
    CHECK(c.got.shares == 200);
    CHECK(c.got.price == 20'000);
}

TEST_CASE("golden: cross trade") {
    const auto msg = bytes({'Q', 0,   1,    0,    0,   0,   0,   0,   0, 0,
                            1,   0,   0,    0,    1,   0,   0,   0,   0,  // 11 shares, 8 bytes
                            'Z', 'Q', 'A',  'B',  ' ', ' ', ' ', ' ',     // 19 stock
                            0,   0,   0x27, 0x10,                         // 27 price
                            0,   0,   0,    0,    0,   0,   0,   3,       // 31 match
                            'O'});                                        // 39 cross type
    Capture<CrossTrade> c;
    REQUIRE(decode(msg, c) == DecodeStatus::Ok);
    CHECK(c.got.shares == 1ULL << 32);
    CHECK(c.got.price == 10'000);
    CHECK(c.got.match == 3);
    CHECK(c.got.cross_type == 'O');
}

TEST_CASE("every type: size, round trip, and exact-length check") {
    std::set<char> types;
    for_each_type([&]<class M>() {
        CAPTURE(M::kType);
        types.insert(M::kType);
        // Random payload, then fix up the fields that are validated.
        Rng rng(static_cast<std::uint64_t>(M::kType));
        std::vector<std::byte> msg(M::kSize);
        for (auto& b : msg) b = static_cast<std::byte>(rng.below(256));
        msg[0] = static_cast<std::byte>(M::kType);
        msg[5] = std::byte{0};
        if constexpr (requires(M m) { m.side; }) msg[19] = std::byte{'B'};
        if constexpr (requires(M m) {
                          m.ref;
                          m.price;
                      }) {
            const std::size_t off = M::kType == 'U' ? 31 : 32;
            msg[off] = std::byte{0};
        }
        Capture<M> c;
        REQUIRE(decode(msg, c) == DecodeStatus::Ok);
        CHECK(c.n == 1);
        CHECK(encoded(c.got) == msg);  // fails if the fields do not tile the whole message

        auto longer = msg;
        longer.push_back(std::byte{0});
        CHECK(decode(longer, c) == DecodeStatus::BadLength);
        for (std::size_t n = 1; n < M::kSize; ++n) {
            // Copy so that ASan sees any read past the shortened message.
            const std::vector<std::byte> cut(msg.begin(), msg.begin() + static_cast<long>(n));
            CHECK(decode(cut, c) == DecodeStatus::BadLength);
        }
        CHECK(c.n == 1);
    });
    CHECK(types.size() == 23);
}

TEST_CASE("field validation") {
    Capture<AddOrder> c;
    CHECK(decode({}, c) == DecodeStatus::Empty);
    CHECK(decode(bytes({'?', 0, 0}), c) == DecodeStatus::UnknownType);
    AddOrder m = add(1, 'B', 100, 1000);
    m.side = 'X';
    CHECK(decode(encoded(m), c) == DecodeStatus::BadField);
    m.side = 'B';
    m.price = 2'000'000'001;
    CHECK(decode(encoded(m), c) == DecodeStatus::BadField);
    m.price = 2'000'000'000;
    CHECK(decode(encoded(m), c) == DecodeStatus::Ok);
    m.h.timestamp = kNanosPerDay;
    CHECK(decode(encoded(m), c) == DecodeStatus::BadField);
    m.h.timestamp = kNanosPerDay - 1;
    CHECK(decode(encoded(m), c) == DecodeStatus::Ok);
}

TEST_CASE("order lifecycle") {
    BookBuilder b;
    b.on(add(1, 'B', 100, 10'000));
    b.on(add(2, 'B', 200, 10'000));
    b.on(add(3, 'S', 300, 10'100));
    CHECK(*b.best(1, Side::Buy) == LevelView{Price{10'000}, 300, 2});

    OrderExecuted e;
    e.h = at(1);
    e.ref = 1;
    e.shares = 40;
    b.on(e);
    CHECK(b.best(1, Side::Buy)->qty == 260);
    CHECK(b.stats(1).last_price == 10'000);
    OrderExecutedPrice c;
    c.h = at(1);
    c.ref = 1;
    c.shares = 60;
    c.price = 10'050;
    c.printable = 'N';
    b.on(c);
    CHECK(*b.best(1, Side::Buy) == LevelView{Price{10'000}, 200, 1});
    CHECK(b.stats(1).volume == 40);  // non-printable excluded
    OrderCancel x;
    x.h = at(1);
    x.ref = 2;
    x.shares = 150;
    b.on(x);
    CHECK(b.best(1, Side::Buy)->qty == 50);
    OrderReplace u;
    u.h = at(1);
    u.ref = 2;
    u.new_ref = 9;
    u.shares = 70;
    u.price = 9'900;
    b.on(u);
    CHECK(*b.best(1, Side::Buy) == LevelView{Price{9'900}, 70, 1});
    OrderDelete d;
    d.h = at(1);
    d.ref = 2;
    b.on(d);  // old reference is dead
    CHECK(b.feed().anomalies.unknown_order == 1);
    d.ref = 9;
    b.on(d);
    CHECK_FALSE(b.best(1, Side::Buy));
    CHECK(b.open_orders() == 1);
}

TEST_CASE("anomalies are counted and leave the book alone") {
    BookBuilder::Config cfg;
    cfg.max_orders = 2;
    BookBuilder b(cfg);
    b.on(add(1, 'B', 100, 10'000));
    b.on(add(2, 'S', 100, 10'100));
    const auto before = b.depth(1, Side::Buy, 10);
    b.on(add(1, 'B', 100, 10'000));
    b.on(add(3, 'B', 0, 10'000));
    b.on(add(3, 'B', 1, 0));
    b.on(add(3, 'B', 1, 10'000));  // store full
    OrderExecuted e;
    e.h = at(1);
    e.ref = 1;
    e.shares = 101;
    b.on(e);
    e.shares = 0;
    b.on(e);
    e.ref = 77;
    e.shares = 1;
    b.on(e);
    OrderDelete d;
    d.h = at(2);
    d.ref = 1;
    b.on(d);
    OrderReplace u;
    u.h = at(1);
    u.ref = 1;
    u.new_ref = 2;  // collides
    u.shares = 1;
    u.price = 1;
    b.on(u);
    u.new_ref = 5;
    u.shares = 0;
    b.on(u);
    const Anomalies& a = b.feed().anomalies;
    CHECK(a.duplicate_ref == 2);
    CHECK(a.zero_shares == 3);
    CHECK(a.zero_price == 1);
    CHECK(a.capacity == 1);
    CHECK(a.over_reduction == 1);
    CHECK(a.unknown_order == 1);
    CHECK(a.locate_mismatch == 1);
    CHECK(b.depth(1, Side::Buy, 10) == before);
    CHECK(b.open_orders() == 2);
}

TEST_CASE("generated day rebuilds cleanly and deterministically") {
    GeneratorConfig cfg;
    cfg.messages = 100'000;
    const auto data = day(cfg);
    CHECK(data == day(cfg));
    std::array<bool, 256> seen{};
    FrameView frames(data);
    std::span<const std::byte> msg;
    BookBuilder b;
    while (frames.next(msg) == FrameStatus::Message) {
        seen[static_cast<std::size_t>(msg[0])] = true;
        REQUIRE(decode(msg, b) == DecodeStatus::Ok);
    }
    for_each_type([&]<class M>() {
        CAPTURE(M::kType);
        CHECK(seen[static_cast<std::size_t>(M::kType)]);
    });
    CHECK(b.feed().anomalies.total() == 0);
    CHECK(b.crossed_books() == 0);
    CHECK(b.feed().system_event == 'C');
    ReferenceBuilder r;
    CHECK(feed(data, r) == 0);
    CHECK(b.digest() == r.digest());
    // Also printed by scripts/itch_crosscheck.py for the same seed.
    CHECK(b.digest() == 0x86f3c1bc64870e45ULL);
}

TEST_CASE("builders agree on damaged streams") {
    GeneratorConfig cfg;
    cfg.messages = 20'000;
    cfg.symbols = 5;
    const auto clean = day(cfg);
    for (std::uint64_t seed = 1; seed <= 30; ++seed) {
        CAPTURE(seed);
        Rng rng(seed);
        // Rebuild frame by frame, dropping, duplicating and flipping payload bits.
        std::vector<std::byte> data;
        FrameView frames(clean);
        std::span<const std::byte> msg;
        while (frames.next(msg) == FrameStatus::Message) {
            if (rng.below(50) == 0) continue;
            const int copies = rng.below(50) == 0 ? 2 : 1;
            for (int k = 0; k < copies; ++k) {
                const std::size_t start = data.size();
                data.resize(start + 2 + msg.size());
                store_be(data.data() + start, static_cast<std::uint16_t>(msg.size()));
                std::memcpy(data.data() + start + 2, msg.data(), msg.size());
                if (rng.below(20) == 0) {
                    const std::size_t bit = rng.below(static_cast<std::uint32_t>(msg.size() * 8));
                    data[start + 2 + bit / 8] ^= static_cast<std::byte>(1U << bit % 8);
                }
            }
        }
        BookBuilder b;
        ReferenceBuilder r;
        CHECK(feed(data, b) == feed(data, r));
        CHECK(b.feed().anomalies == r.feed().anomalies);
        CHECK(b.feed().anomalies.total() > 0);
        CHECK(b.open_orders() == r.open_orders());
        CHECK(b.digest() == r.digest());
    }
}

TEST_CASE("frame reader matches in-memory framing through a dribbling pipe") {
    GeneratorConfig cfg;
    cfg.messages = 5'000;
    const auto data = day(cfg);
    int fds[2];
    REQUIRE(::pipe(fds) == 0);
    std::thread writer([&] {
        Rng rng(1);
        std::size_t pos = 0;
        while (pos < data.size()) {
            const std::size_t n = std::min<std::size_t>(1 + rng.below(300), data.size() - pos);
            const ssize_t w = ::write(fds[1], data.data() + pos, n);
            if (w <= 0) break;
            pos += static_cast<std::size_t>(w);
        }
        ::close(fds[1]);
    });
    FrameReader reader(fds[0], 0);  // clamps to the minimum buffer
    FrameView view(data);
    std::span<const std::byte> a;
    std::span<const std::byte> b;
    for (;;) {
        const FrameStatus sa = reader.next(a);
        const FrameStatus sb = view.next(b);
        REQUIRE(sa == sb);
        if (sa != FrameStatus::Message) break;
        REQUIRE(std::equal(a.begin(), a.end(), b.begin(), b.end()));
    }
    CHECK(reader.bytes() == data.size());
    writer.join();
    ::close(fds[0]);
}

TEST_CASE("truncation is reported at every cut") {
    GeneratorConfig cfg;
    cfg.messages = 10;
    cfg.symbols = 2;
    const auto data = day(cfg);
    std::set<std::size_t> boundaries{0};
    {
        FrameView f(data);
        std::span<const std::byte> m;
        std::size_t pos = 0;
        while (f.next(m) == FrameStatus::Message) boundaries.insert(pos += 2 + m.size());
    }
    for (std::size_t cut = 0; cut <= data.size(); ++cut) {
        const auto part = std::span(data).first(cut);
        FrameView f(part);
        std::span<const std::byte> m;
        FrameStatus s;
        while ((s = f.next(m)) == FrameStatus::Message) {
        }
        CHECK(s == (boundaries.contains(cut) ? FrameStatus::End : FrameStatus::Truncated));
    }
    const auto with_zero = bytes({0, 0, 0, 1});
    FrameView zero(with_zero);
    std::span<const std::byte> m;
    CHECK(zero.next(m) == FrameStatus::EndOfSession);
}

TEST_CASE("decode plus rebuild allocates nothing once books exist") {
    GeneratorConfig cfg;
    cfg.messages = 60'000;
    const auto data = day(cfg);
    BookBuilder::Config bc;
    bc.ladder.sparse_reserve = 1024;
    BookBuilder b(bc);
    FrameView frames(data);
    std::span<const std::byte> msg;
    for (int i = 0; i < 5'000 && frames.next(msg) == FrameStatus::Message; ++i) decode(msg, b);
    const std::uint64_t before = titan::test::allocations();
    while (frames.next(msg) == FrameStatus::Message) decode(msg, b);
    CHECK(titan::test::allocations() == before);
}
