#pragma once

#include <cstdint>
#include <type_traits>

#include "titan/core/hash.hpp"
#include "titan/core/types.hpp"

namespace titan {

enum class EventKind : std::uint8_t {
    Accepted = 1,  // passed validation, about to match. qty = full size
    Rejected = 2,
    Rested = 3,    // now on the book with `leaves`
    Executed = 4,  // order = maker, contra = taker, leaves = maker leaves
    Canceled = 5,  // qty removed. `on_book` says whether it had been resting
    Replaced = 6,  // `kept` set: shrunk in place. Clear: pulled, may match, may rest again
    StateChanged = 7,
};

enum class Reason : std::uint8_t {
    None = 0,
    UserCancel,
    IocRemainder,
    FokUnfillable,
    SelfTrade,
    // rejects
    MalformedCommand,
    UnknownSymbol,
    UnknownClient,
    ClientDisabled,
    NotTrading,
    BadPrice,
    BadTick,
    BadQty,
    BadLot,
    PriceBand,
    MaxOrderQty,
    MaxNotional,
    MaxOpenOrders,
    PositionLimit,
    BookFull,
    UnknownOrder,
    NotOwner,
};

struct Event {
    SeqNo seq{0};      // dense, per engine
    SeqNo command{0};  // sequence of the command that caused it
    Nanos ts{0};
    std::uint64_t token{0};
    OrderId order{};
    OrderId contra{};
    ClientId client{};
    ClientId contra_client{};
    Price price{};
    Qty qty{0};
    Qty leaves{0};
    Qty contra_leaves{0};
    SymbolId symbol{};
    EventKind kind{};
    Side side{};  // side of `order`
    Reason reason{Reason::None};
    std::uint8_t on_book{0};
    std::uint8_t kept{0};
    std::uint8_t reserved{0};
};
static_assert(sizeof(Event) == 80 && std::is_trivially_copyable_v<Event>);

inline void hash_into(StateHash& h, const Event& e) noexcept {
    h.add(e.seq);
    h.add(e.command);
    h.add(e.ts);
    h.add(e.token);
    h.add(e.order);
    h.add(e.contra);
    h.add(e.client);
    h.add(e.contra_client);
    h.add(e.price.v);
    h.add(e.qty);
    h.add(e.leaves);
    h.add(e.contra_leaves);
    h.add(e.symbol);
    h.add(e.kind);
    h.add(e.side);
    h.add(e.reason);
    h.add(e.on_book);
    h.add(e.kept);
}

template <class S>
concept EventSink = requires(S& s, const Event& e) { s.on_event(e); };

struct NullSink {
    void on_event(const Event&) noexcept {}
};

}  // namespace titan
