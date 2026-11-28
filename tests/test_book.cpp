#include <doctest/doctest.h>

#include "book_fixture.hpp"

using namespace titan;
using namespace titan::test;

// Every behavioural case runs against every book implementation.
#define BOOK_CASE(name) TEST_CASE_TEMPLATE(name, Maker, ReferenceMaker, FlatMaker, SparseMaker)

constexpr auto B = Side::Buy;
constexpr auto S = Side::Sell;

BOOK_CASE("empty book") {
    Maker m;
    CHECK_FALSE(m.book.best(B));
    CHECK_FALSE(m.book.best(S));
    CHECK_FALSE(m.book.cancel(OrderId{1}));
    CHECK(m.book.depth(B, 10).empty());
    Recorder r;
    const auto res = m.book.submit(market(1, B, 10), r);
    CHECK(res.outcome == Outcome::RemainderKilled);
    CHECK(res.leaves == 10);
    CHECK(m.book.order_count() == 0);
}

BOOK_CASE("price priority, then time priority") {
    Maker m;
    Recorder r;
    m.book.submit(limit(1, S, 1010, 10, 1), r);
    m.book.submit(limit(2, S, 1000, 10, 2), r);
    m.book.submit(limit(3, S, 1000, 10, 3), r);
    const auto res = m.book.submit(limit(4, B, 1010, 25, 9), r);
    CHECK(res.outcome == Outcome::Filled);
    REQUIRE(r.fills.size() == 3);
    CHECK(r.fills[0].maker == OrderId{2});
    CHECK(r.fills[1].maker == OrderId{3});
    CHECK(r.fills[2].maker == OrderId{1});
    CHECK(r.fills[0].price == Price{1000});
    CHECK(r.fills[2].price == Price{1010});  // trades at the maker's price
    CHECK(r.fills[2].qty == 5);
    CHECK(r.fills[2].maker_leaves == 5);
    CHECK(m.book.find(OrderId{1})->qty == 5);
}

BOOK_CASE("a partially filled maker keeps its place") {
    Maker m;
    Recorder r;
    m.book.submit(limit(1, B, 1000, 10, 1), r);
    m.book.submit(limit(2, B, 1000, 10, 2), r);
    m.book.submit(limit(3, S, 1000, 4, 9), r);
    m.book.submit(limit(4, S, 1000, 8, 9), r);
    REQUIRE(r.fills.size() == 3);
    CHECK(r.fills[0].maker == OrderId{1});
    CHECK(r.fills[1].maker == OrderId{1});
    CHECK(r.fills[1].qty == 6);
    CHECK(r.fills[2].maker == OrderId{2});
}

BOOK_CASE("limit remainder rests and the book does not cross") {
    Maker m;
    Recorder r;
    m.book.submit(limit(1, S, 1000, 5, 1), r);
    const auto res = m.book.submit(limit(2, B, 1005, 8, 2), r);
    CHECK(res.outcome == Outcome::Rested);
    CHECK(res.leaves == 3);
    CHECK(*m.book.best(B) == Price{1005});
    CHECK_FALSE(m.book.best(S));
}

BOOK_CASE("ioc") {
    Maker m;
    Recorder r;
    m.book.submit(limit(1, S, 1000, 5, 1), r);
    m.book.submit(limit(2, S, 1001, 5, 1), r);
    const auto res = m.book.submit(with(limit(3, B, 1000, 8, 2), Tif::Ioc), r);
    CHECK(res.outcome == Outcome::RemainderKilled);
    CHECK(res.leaves == 3);
    CHECK_FALSE(m.book.best(B));
    CHECK(*m.book.best(S) == Price{1001});
}

BOOK_CASE("fok is all or nothing") {
    Maker m;
    Recorder r;
    m.book.submit(limit(1, S, 1000, 5, 1), r);
    m.book.submit(limit(2, S, 1001, 5, 1), r);
    auto res = m.book.submit(with(limit(3, B, 1001, 11, 2), Tif::Fok), r);
    CHECK(res.outcome == Outcome::FokKilled);
    CHECK(res.leaves == 11);
    CHECK(r.fills.empty());
    CHECK(m.book.order_count() == 2);
    res = m.book.submit(with(limit(4, B, 1000, 6, 2), Tif::Fok), r);  // price limits the fill
    CHECK(res.outcome == Outcome::FokKilled);
    res = m.book.submit(with(limit(5, B, 1001, 10, 2), Tif::Fok), r);
    CHECK(res.outcome == Outcome::Filled);
    CHECK(m.book.order_count() == 0);
}

BOOK_CASE("market order sweeps and never rests") {
    Maker m;
    Recorder r;
    m.book.submit(limit(1, B, 1000, 5, 1), r);
    m.book.submit(limit(2, B, 10, 5, 1), r);
    const auto res = m.book.submit(market(3, S, 12, 2), r);
    CHECK(res.outcome == Outcome::RemainderKilled);
    CHECK(res.leaves == 2);
    CHECK(r.fills.size() == 2);
    CHECK_FALSE(m.book.best(S));
}

BOOK_CASE("cancel from head, middle and tail") {
    for (const std::uint64_t victim : {1, 2, 3}) {
        Maker m;
        Recorder r;
        for (const std::uint64_t id : {1, 2, 3}) m.book.submit(limit(id, B, 1000, 10, 1), r);
        const auto gone = m.book.cancel(OrderId{victim});
        REQUIRE(gone);
        CHECK(gone->id == OrderId{victim});
        CHECK_FALSE(m.book.cancel(OrderId{victim}));
        const auto left = orders(m.book, B);
        REQUIRE(left.size() == 2);
        CHECK(left[0].id < left[1].id);
        CHECK(m.book.depth(B, 1)[0] == LevelView{Price{1000}, 20, 2});
    }
}

BOOK_CASE("cancelling the last order removes the level") {
    Maker m;
    Recorder r;
    m.book.submit(limit(1, S, 1000, 10), r);
    m.book.submit(limit(2, S, 1002, 10), r);
    m.book.cancel(OrderId{1});
    CHECK(*m.book.best(S) == Price{1002});
    m.book.cancel(OrderId{2});
    CHECK_FALSE(m.book.best(S));
}

BOOK_CASE("reduce keeps priority and rejects growth") {
    Maker m;
    Recorder r;
    m.book.submit(limit(1, B, 1000, 10, 1), r);
    m.book.submit(limit(2, B, 1000, 10, 1), r);
    CHECK(m.book.reduce_to(OrderId{1}, 4));
    CHECK_FALSE(m.book.reduce_to(OrderId{1}, 5));
    CHECK_FALSE(m.book.reduce_to(OrderId{1}, 0));
    CHECK_FALSE(m.book.reduce_to(OrderId{7}, 1));
    CHECK(m.book.depth(B, 1)[0].qty == 14);
    m.book.submit(limit(3, S, 1000, 4, 2), r);
    CHECK(r.fills[0].maker == OrderId{1});
    CHECK_FALSE(m.book.find(OrderId{1}));
}

BOOK_CASE("self-trade: cancel newest") {
    Maker m;
    Recorder r;
    m.book.submit(limit(1, S, 1000, 5, 2), r);
    m.book.submit(limit(2, S, 1000, 5, 1), r);
    m.book.submit(limit(3, S, 1000, 5, 2), r);
    const auto res = m.book.submit(with(limit(4, B, 1000, 15, 1), StpPolicy::CancelNewest), r);
    CHECK(res.outcome == Outcome::StpKilled);
    CHECK(res.leaves == 10);
    CHECK(r.fills.size() == 1);
    CHECK(r.stp.empty());
    CHECK(m.book.order_count() == 2);
}

BOOK_CASE("self-trade: cancel oldest") {
    Maker m;
    Recorder r;
    m.book.submit(limit(1, S, 1000, 5, 1), r);
    m.book.submit(limit(2, S, 1000, 5, 2), r);
    const auto res = m.book.submit(with(limit(3, B, 1000, 5, 1), StpPolicy::CancelOldest), r);
    CHECK(res.outcome == Outcome::Filled);
    REQUIRE(r.stp.size() == 1);
    CHECK(r.stp[0].id == OrderId{1});
    CHECK(r.fills[0].maker == OrderId{2});
    CHECK(m.book.order_count() == 0);
}

BOOK_CASE("self-trade: cancel both, and none") {
    Maker m;
    Recorder r;
    m.book.submit(limit(1, S, 1000, 5, 1), r);
    auto res = m.book.submit(with(limit(2, B, 1000, 5, 1), StpPolicy::CancelBoth), r);
    CHECK(res.outcome == Outcome::StpKilled);
    CHECK(m.book.order_count() == 0);
    m.book.submit(limit(3, S, 1000, 5, 1), r);
    res = m.book.submit(with(limit(4, B, 1000, 5, 1), StpPolicy::None), r);
    CHECK(res.outcome == Outcome::Filled);
}

BOOK_CASE("fok does not count own liquidity") {
    Maker m;
    Recorder r;
    m.book.submit(limit(1, S, 1000, 5, 2), r);
    m.book.submit(limit(2, S, 1000, 5, 1), r);
    m.book.submit(limit(3, S, 1000, 5, 2), r);
    const auto fok = with(limit(4, B, 1000, 10, 1), Tif::Fok);
    CHECK(m.book.submit(with(fok, StpPolicy::CancelNewest), r).outcome == Outcome::FokKilled);
    CHECK(m.book.submit(with(fok, StpPolicy::CancelBoth), r).outcome == Outcome::FokKilled);
    CHECK(r.fills.empty());
    CHECK(m.book.submit(with(fok, StpPolicy::CancelOldest), r).outcome == Outcome::Filled);
    CHECK(r.stp.size() == 1);
}

BOOK_CASE("depth is aggregated and sorted") {
    Maker m;
    Recorder r;
    m.book.submit(limit(1, B, 1000, 1), r);
    m.book.submit(limit(2, B, 1002, 2), r);
    m.book.submit(limit(3, B, 1000, 4), r);
    m.book.submit(limit(4, S, 1010, 8), r);
    m.book.submit(limit(5, S, 1005, 16), r);
    const std::vector<LevelView> bids{{Price{1002}, 2, 1}, {Price{1000}, 5, 2}};
    CHECK(m.book.depth(B, 10) == bids);
    const std::vector<LevelView> asks{{Price{1005}, 16, 1}, {Price{1010}, 8, 1}};
    CHECK(m.book.depth(S, 10) == asks);
    CHECK(m.book.depth(S, 1).size() == 1);
}

BOOK_CASE("extreme prices and quantities") {
    Maker m;
    Recorder r;
    const Qty big = 0xffff'ffffU;
    m.book.submit(limit(1, S, kMaxPrice, big, 1), r);
    m.book.submit(limit(2, S, kMaxPrice, big, 1), r);
    m.book.submit(limit(3, B, 1, big, 1), r);
    CHECK(m.book.depth(S, 1)[0].qty == QtySum{big} * 2);
    const auto res = m.book.submit(limit(4, B, kMaxPrice, big, 2), r);
    CHECK(res.outcome == Outcome::Filled);
    CHECK(*m.book.best(B) == Price{1});
}
