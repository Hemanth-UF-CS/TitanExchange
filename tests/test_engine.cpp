#include <doctest/doctest.h>

#include <span>

#include "engine_fixture.hpp"

using namespace titan;
using namespace titan::test;

constexpr auto B = Side::Buy;
constexpr auto S = Side::Sell;

#define ENGINE_CASE(name) TEST_CASE_TEMPLATE(name, Engine, FlatEngine, ReferenceEngine)

namespace {
template <class Engine>
Reason reason_of(Engine& e, const Command& c) {
    Collect out;
    e.process(c, out);
    REQUIRE(out.events.size() >= 1);
    return out.events[0].kind == EventKind::Rejected ? out.events[0].reason : Reason::None;
}
}  // namespace

ENGINE_CASE("event sequence for a partial fill that rests") {
    Engine e(small_config());
    Collect out;
    e.process(new_order(0, S, 1'000'000, 5), out);
    e.process(new_order(1, B, 1'000'100, 8), out);
    REQUIRE(out.events.size() == 5);
    CHECK(out.events[0].kind == EventKind::Accepted);
    CHECK(out.events[1].kind == EventKind::Rested);
    CHECK(out.events[2].kind == EventKind::Accepted);
    const Event& x = out.events[3];
    CHECK(x.kind == EventKind::Executed);
    CHECK(x.order == OrderId{1});
    CHECK(x.contra == OrderId{2});
    CHECK(x.price == Price{1'000'000});
    CHECK(x.leaves == 0);
    CHECK(x.contra_leaves == 3);
    CHECK(out.events[4].kind == EventKind::Rested);
    CHECK(out.events[4].leaves == 3);
    for (std::size_t i = 0; i < out.events.size(); ++i) CHECK(out.events[i].seq == i + 1);
    CHECK(out.events[4].command == 2);
    CHECK(e.risk().net(ClientId{1}, SymbolId{0}) == 5);
    CHECK(e.risk().net(ClientId{0}, SymbolId{0}) == -5);
    CHECK(e.risk().open(ClientId{1}, SymbolId{0}, B) == 3);
    CHECK(e.risk().open_orders(ClientId{0}) == 0);
}

ENGINE_CASE("instruments are independent") {
    Engine e(small_config());
    Collect out;
    e.process(new_order(0, S, 1'000'000, 5, Tif::Day, 0), out);
    e.process(new_order(1, B, 1'000'000, 5, Tif::Day, 1), out);
    CHECK(e.book(SymbolId{0}).order_count() == 1);
    CHECK(e.book(SymbolId{1}).order_count() == 1);
    CHECK(reason_of(e, cancel(0, 1, 1)) == Reason::UnknownOrder);  // right id, wrong symbol
}

ENGINE_CASE("validation rejects") {
    EngineConfig cfg = small_config();
    cfg.instruments[0].lot = 10;
    Engine e(cfg);
    CHECK(reason_of(e, new_order(0, B, 1'000'000, 10, Tif::Day, 9)) == Reason::UnknownSymbol);
    CHECK(reason_of(e, new_order(9, B, 1'000'000, 10)) == Reason::UnknownClient);
    CHECK(reason_of(e, new_order(0, B, 0, 10)) == Reason::BadPrice);
    CHECK(reason_of(e, new_order(0, B, -100, 10)) == Reason::BadPrice);
    CHECK(reason_of(e, new_order(0, B, kMaxPrice + 100, 10)) == Reason::BadPrice);
    CHECK(reason_of(e, new_order(0, B, 1'000'001, 10)) == Reason::BadTick);
    CHECK(reason_of(e, new_order(0, B, 1'000'000, 0)) == Reason::BadQty);
    CHECK(reason_of(e, new_order(0, B, 1'000'000, 15)) == Reason::BadLot);
    Command c = new_order(0, B, 1'000'000, 10);
    c.side = static_cast<Side>(2);
    CHECK(reason_of(e, c) == Reason::MalformedCommand);
    c = new_order(0, B, 1'000'000, 10);
    c.kind = static_cast<CommandKind>(99);
    CHECK(reason_of(e, c) == Reason::MalformedCommand);
    CHECK(reason_of(e, cancel(0, 77)) == Reason::UnknownOrder);
    CHECK(reason_of(e, new_order(0, B, 1'000'000, 10)) == Reason::None);
    CHECK(reason_of(e, cancel(1, 1)) == Reason::NotOwner);
    CHECK(e.open_orders() == 1);
}

ENGINE_CASE("limits") {
    EngineConfig cfg = small_config();
    cfg.clients[0].max_order_qty = 100;
    cfg.clients[0].max_open_orders = 2;
    cfg.clients[1].max_notional = 1'000'000ULL * 50;
    cfg.clients[2].max_position = 100;
    Engine e(cfg);
    CHECK(reason_of(e, new_order(0, B, 1'000'000, 101)) == Reason::MaxOrderQty);
    CHECK(reason_of(e, new_order(0, B, 1'000'000, 100)) == Reason::None);
    CHECK(reason_of(e, new_order(0, B, 1'000'000, 100)) == Reason::None);
    CHECK(reason_of(e, new_order(0, B, 1'000'000, 1)) == Reason::MaxOpenOrders);
    CHECK(reason_of(e, replace(0, 1, 1'000'000, 101)) == Reason::MaxOrderQty);
    CHECK(reason_of(e, replace(0, 1, 999'900, 100)) == Reason::None);  // at the cap, still allowed
    CHECK(reason_of(e, new_order(1, B, 1'000'000, 51)) == Reason::MaxNotional);
    CHECK(reason_of(e, new_order(1, B, 1'000'000, 50)) == Reason::None);
    // Worst-case position: open buys count in full, sells are tracked separately.
    CHECK(reason_of(e, new_order(2, B, 900'000, 60)) == Reason::None);
    CHECK(reason_of(e, new_order(2, B, 900'000, 41)) == Reason::PositionLimit);
    CHECK(reason_of(e, new_order(2, B, 900'000, 40)) == Reason::None);
    CHECK(reason_of(e, new_order(2, S, 1'100'000, 100)) == Reason::None);
    CHECK(reason_of(e, new_order(2, S, 1'100'000, 1)) == Reason::PositionLimit);
}

ENGINE_CASE("price band and market collar") {
    EngineConfig cfg = small_config();
    cfg.instruments[0].band_bps = 100;  // 1%
    Engine e(cfg);
    CHECK(reason_of(e, new_order(0, B, 1'010'100, 1)) == Reason::PriceBand);
    CHECK(reason_of(e, new_order(0, B, 989'900, 1)) == Reason::PriceBand);
    CHECK(reason_of(e, new_order(0, S, 1'009'900, 5)) == Reason::None);
    Collect out;
    e.process(new_order(0, S, 1'010'000, 5), out);
    Command m = new_order(1, B, 0, 20);
    m.type = OrdType::Market;
    out.events.clear();
    e.process(m, out);
    // Both asks are inside the collar, the rest is killed instead of resting.
    REQUIRE(out.events.size() == 4);
    CHECK(out.events[3].kind == EventKind::Canceled);
    CHECK(out.events[3].reason == Reason::IocRemainder);
    CHECK(out.events[3].qty == 10);
    CHECK(e.reference(SymbolId{0}) == Price{1'010'000});
    CHECK(e.open_orders() == 0);
}

ENGINE_CASE("replace semantics") {
    Engine e(small_config());
    Collect out;
    e.process(new_order(0, B, 1'000'000, 10), out);
    e.process(new_order(1, B, 1'000'000, 10), out);
    e.process(replace(0, 1, 1'000'000, 6), out);
    CHECK(out.last().kept == 1);
    CHECK(out.last().contra_leaves == 10);
    e.process(new_order(2, S, 1'000'000, 6), out);
    CHECK(out.last().order == OrderId{1});  // kept its place
    e.process(new_order(0, B, 1'000'000, 5), out);
    e.process(replace(1, 2, 1'000'000, 11), out);  // growing loses it
    out.events.clear();
    e.process(new_order(2, S, 1'000'000, 5), out);
    CHECK(out.last().order == OrderId{4});
    // A replace can trade.
    e.process(new_order(3, S, 1'000'500, 4), out);
    out.events.clear();
    e.process(replace(1, 2, 1'000'500, 11), out);
    REQUIRE(out.events.size() == 3);
    CHECK(out.events[0].kind == EventKind::Replaced);
    CHECK(out.events[1].kind == EventKind::Executed);
    CHECK(out.events[2].kind == EventKind::Rested);
    CHECK(out.events[2].leaves == 7);
    CHECK(out.events[2].order == OrderId{2});
}

ENGINE_CASE("trading state and kill switch") {
    Engine e(small_config());
    CHECK(reason_of(e, new_order(0, B, 1'000'000, 1)) == Reason::None);
    Command halt;
    halt.kind = CommandKind::SetState;
    halt.arg = raw(TradingState::Halted);
    CHECK(reason_of(e, halt) == Reason::None);
    CHECK(reason_of(e, new_order(0, B, 1'000'000, 1)) == Reason::NotTrading);
    CHECK(reason_of(e, replace(0, 1, 999'900, 1)) == Reason::NotTrading);
    CHECK(reason_of(e, cancel(0, 1)) == Reason::None);
    halt.arg = raw(TradingState::Trading);
    CHECK(reason_of(e, halt) == Reason::None);
    Command kill;
    kill.kind = CommandKind::SetClient;
    kill.client = ClientId{0};
    CHECK(reason_of(e, kill) == Reason::None);
    CHECK(reason_of(e, new_order(0, B, 1'000'000, 1)) == Reason::ClientDisabled);
    CHECK(reason_of(e, new_order(1, B, 1'000'000, 1)) == Reason::None);
}

ENGINE_CASE("a full order store rejects day orders but not IOC") {
    EngineConfig cfg = small_config();
    cfg.max_orders = 2;
    Engine e(cfg);
    CHECK(reason_of(e, new_order(0, B, 1'000'000, 1)) == Reason::None);
    CHECK(reason_of(e, new_order(0, B, 1'000'000, 1)) == Reason::None);
    CHECK(reason_of(e, new_order(0, B, 1'000'000, 1)) == Reason::BookFull);
    CHECK(reason_of(e, new_order(1, S, 1'000'000, 1, Tif::Ioc)) == Reason::None);
    CHECK(e.open_orders() == 1);
    CHECK(reason_of(e, new_order(0, B, 1'000'000, 1)) == Reason::None);
}

ENGINE_CASE("save and load round-trip, then behave identically") {
    const EngineConfig cfg = small_config();
    Engine a(cfg);
    sim::WorkloadConfig wc;
    wc.symbols = 2;
    wc.clients = 4;
    sim::Workload w(wc);
    for (int i = 0; i < 20'000; ++i) a.process(w.next(), w);
    std::vector<std::byte> blob;
    ByteWriter bw(blob);
    a.save(bw);
    Engine b(cfg);
    ByteReader br(blob);
    REQUIRE(b.load(br));
    CHECK(br.done());
    CHECK(a.state_hash() == b.state_hash());
    for (int i = 0; i < 20'000; ++i) {
        const Command c = w.next();
        Collect x;
        Collect y;
        a.process(c, x);
        b.process(c, y);
        StateHash hx;
        StateHash hy;
        for (const Event& ev : x.events) {
            hash_into(hx, ev);
            w.on_event(ev);
        }
        for (const Event& ev : y.events) hash_into(hy, ev);
        REQUIRE(hx.value() == hy.value());
    }
    CHECK(a.state_hash() == b.state_hash());
    for (std::size_t cut = 0; cut < blob.size(); cut += 97) {
        Engine c(cfg);
        const auto part = std::span(blob).first(cut);
        ByteReader r(part);
        CHECK_FALSE(c.load(r));
    }
}
