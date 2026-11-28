#pragma once

#include <compare>
#include <cstdint>
#include <type_traits>

namespace titan {

// Identifiers are scoped enums: no arithmetic, no implicit mixing, no overhead.
enum class OrderId : std::uint64_t {};
enum class ClientId : std::uint32_t {};
enum class SymbolId : std::uint16_t {};

template <class E>
    requires std::is_enum_v<E>
constexpr auto raw(E e) noexcept {
    return static_cast<std::underlying_type_t<E>>(e);
}

// Prices are integers in units of 1e-4 currency, matching ITCH Price(4). The largest ITCH price is
// 2'000'000'000, which still fits a signed 32-bit integer.
struct Price {
    std::int32_t v{0};
    constexpr auto operator<=>(const Price&) const = default;
};
inline constexpr std::int32_t kMaxPrice = 2'000'000'000;

// Single-order quantities are 32 bit. Anything that sums them uses 64.
using Qty = std::uint32_t;
using QtySum = std::uint64_t;
using SeqNo = std::uint64_t;
using Nanos = std::uint64_t;

enum class Side : std::uint8_t { Buy = 0, Sell = 1 };
enum class OrdType : std::uint8_t { Limit = 0, Market = 1 };
enum class Tif : std::uint8_t { Day = 0, Ioc = 1, Fok = 2 };

// What happens when an order would trade against another order of the same client.
enum class StpPolicy : std::uint8_t {
    None = 0,          // let it trade
    CancelNewest = 1,  // kill the rest of the incoming order
    CancelOldest = 2,  // pull the resting order, keep matching
    CancelBoth = 3,
};

constexpr Side opposite(Side s) noexcept {
    return s == Side::Buy ? Side::Sell : Side::Buy;
}

// True when `a` is strictly more aggressive than `b` on side `s`.
constexpr bool better(Side s, Price a, Price b) noexcept {
    return s == Side::Buy ? a > b : a < b;
}

// Would an order on side `taker` limited at `limit` accept trading at `resting`?
constexpr bool crosses(Side taker, Price limit, Price resting) noexcept {
    return taker == Side::Buy ? resting <= limit : resting >= limit;
}

}  // namespace titan
