#pragma once

#include <concepts>
#include <cstdint>
#include <optional>

#include "titan/core/types.hpp"

namespace titan {

struct IncomingOrder {
    OrderId id{};
    ClientId client{};
    Side side{};
    OrdType type{OrdType::Limit};
    Tif tif{Tif::Day};
    StpPolicy stp{StpPolicy::CancelNewest};
    Price price{};  // ignored for market orders
    Qty qty{};
};

struct RestingOrder {
    OrderId id{};
    ClientId client{};
    Side side{};
    Price price{};
    Qty qty{};
    bool operator==(const RestingOrder&) const = default;
};

struct LevelView {
    Price price{};
    QtySum qty{};
    std::uint32_t orders{};
    bool operator==(const LevelView&) const = default;
};

struct Fill {
    OrderId maker{};
    ClientId maker_client{};
    Price price{};
    Qty qty{};
    Qty maker_leaves{};
    Qty taker_leaves{};
};

enum class Outcome : std::uint8_t {
    Filled,           // nothing left
    Rested,           // remainder is on the book
    RemainderKilled,  // IOC / market remainder cancelled
    FokKilled,        // could not fill in full; book untouched
    StpKilled,        // remainder cancelled by self-trade prevention
};

struct SubmitResult {
    Outcome outcome{};
    Qty leaves{};  // resting quantity when Rested, cancelled quantity otherwise
};

// Receives callbacks while a book is matching. Order of calls is part of the contract.
template <class L>
concept BookListener = requires(L& l, const Fill& f, const RestingOrder& r) {
    l.on_fill(f);
    l.on_stp_cancel(r);
};

struct NullListener {
    void on_fill(const Fill&) noexcept {}
    void on_stp_cancel(const RestingOrder&) noexcept {}
};

}  // namespace titan
