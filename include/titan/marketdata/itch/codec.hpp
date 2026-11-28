#pragma once

#include <array>
#include <concepts>
#include <cstring>
#include <span>

#include "titan/core/endian.hpp"
#include "titan/core/platform.hpp"
#include "titan/core/types.hpp"
#include "titan/marketdata/itch/messages.hpp"

namespace titan::itch {

enum class DecodeStatus : std::uint8_t {
    Ok,
    Empty,
    UnknownType,
    BadLength,  // payload length differs from the specification's for this type
    BadField,   // timestamp past midnight, side not B/S, price above the Price(4) maximum
};

namespace detail {

struct ReadField {
    const std::byte* base;
    void operator()(std::size_t off, char& c) const noexcept { c = static_cast<char>(base[off]); }
    template <std::unsigned_integral T>
    void operator()(std::size_t off, T& v) const noexcept {
        v = load_be<T>(base + off);
    }
    template <std::size_t N>
    void operator()(std::size_t off, std::array<char, N>& a) const noexcept {
        std::memcpy(a.data(), base + off, N);
    }
};

struct WriteField {
    std::byte* base;
    void operator()(std::size_t off, char c) const noexcept { base[off] = std::byte(c); }
    template <std::unsigned_integral T>
    void operator()(std::size_t off, T v) const noexcept {
        store_be(base + off, v);
    }
    template <std::size_t N>
    void operator()(std::size_t off, const std::array<char, N>& a) const noexcept {
        std::memcpy(base + off, a.data(), N);
    }
};

template <class M>
bool plausible(const M& m) noexcept {
    if (m.h.timestamp >= kNanosPerDay) return false;
    if constexpr (requires { m.side; }) {
        if (m.side != 'B' && m.side != 'S') return false;
    }
    if constexpr (requires {
                      m.ref;
                      m.price;
                  }) {
        if (m.price > static_cast<std::uint32_t>(kMaxPrice)) return false;
    }
    return true;
}

}  // namespace detail

// Caller guarantees at least M::kSize readable bytes.
template <class M>
inline M read_message(const std::byte* p) noexcept {
    M m;
    m.h.locate = load_be<std::uint16_t>(p + 1);
    m.h.tracking = load_be<std::uint16_t>(p + 3);
    m.h.timestamp = load_be48(p + 5);
    m.visit(detail::ReadField{p});
    return m;
}

// Writes exactly M::kSize bytes.
template <class M>
inline void write_message(std::byte* p, const M& msg) noexcept {
    M m = msg;
    p[0] = std::byte(M::kType);
    store_be(p + 1, m.h.locate);
    store_be(p + 3, m.h.tracking);
    store_be48(p + 5, m.h.timestamp);
    m.visit(detail::WriteField{p});
}

// Decodes one message and calls handler.on(const M&). Never reads outside `msg`.
template <class Handler>
inline DecodeStatus decode(std::span<const std::byte> msg, Handler& handler) {
    if (TITAN_UNLIKELY(msg.empty())) return DecodeStatus::Empty;

    const auto deliver = [&]<class M>() -> DecodeStatus {
        if (TITAN_UNLIKELY(msg.size() != M::kSize)) return DecodeStatus::BadLength;
        const M m = read_message<M>(msg.data());
        if (TITAN_UNLIKELY(!detail::plausible(m))) return DecodeStatus::BadField;
        handler.on(m);
        return DecodeStatus::Ok;
    };

    switch (static_cast<char>(msg[0])) {
        case 'A':
            return deliver.template operator()<AddOrder>();
        case 'D':
            return deliver.template operator()<OrderDelete>();
        case 'U':
            return deliver.template operator()<OrderReplace>();
        case 'E':
            return deliver.template operator()<OrderExecuted>();
        case 'X':
            return deliver.template operator()<OrderCancel>();
        case 'F':
            return deliver.template operator()<AddOrderMpid>();
        case 'C':
            return deliver.template operator()<OrderExecutedPrice>();
        case 'P':
            return deliver.template operator()<Trade>();
        case 'Q':
            return deliver.template operator()<CrossTrade>();
        case 'B':
            return deliver.template operator()<BrokenTrade>();
        case 'I':
            return deliver.template operator()<NetOrderImbalance>();
        case 'S':
            return deliver.template operator()<SystemEvent>();
        case 'R':
            return deliver.template operator()<StockDirectory>();
        case 'H':
            return deliver.template operator()<TradingAction>();
        case 'Y':
            return deliver.template operator()<RegSho>();
        case 'L':
            return deliver.template operator()<MarketParticipantPosition>();
        case 'V':
            return deliver.template operator()<MwcbDecline>();
        case 'W':
            return deliver.template operator()<MwcbStatus>();
        case 'K':
            return deliver.template operator()<IpoQuotingPeriod>();
        case 'J':
            return deliver.template operator()<LuldCollar>();
        case 'h':
            return deliver.template operator()<OperationalHalt>();
        case 'N':
            return deliver.template operator()<RetailInterest>();
        case 'O':
            return deliver.template operator()<DirectListing>();
        default:
            return DecodeStatus::UnknownType;
    }
}

// Base for handlers that care about a few types: `using IgnoreAll::on;` and overload the rest.
struct IgnoreAll {
    template <class M>
    void on(const M&) noexcept {}
};

}  // namespace titan::itch
