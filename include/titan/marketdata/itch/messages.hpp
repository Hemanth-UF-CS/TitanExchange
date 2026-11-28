#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace titan::itch {

// NASDAQ TotalView-ITCH 5.0 (specification revision of 28 April 2023). Every message starts with
// type(1) locate(2) tracking(2) timestamp(6). Offsets below are copied from the specification's
// tables and are relative to the type byte.

using Alpha4 = std::array<char, 4>;
using Alpha2 = std::array<char, 2>;
using Stock = std::array<char, 8>;
using OrderRef = std::uint64_t;

struct Header {
    std::uint16_t locate{0};
    std::uint16_t tracking{0};
    std::uint64_t timestamp{0};  // nanoseconds since midnight, 48 bits on the wire
};
inline constexpr std::size_t kHeaderSize = 11;
inline constexpr std::size_t kMaxMessageSize = 50;
inline constexpr std::uint64_t kNanosPerDay = 86'400'000'000'000ULL;

#define TITAN_ITCH(type, size)                   \
    static constexpr char kType = (type);        \
    static constexpr std::size_t kSize = (size); \
    Header h {}

struct SystemEvent {
    TITAN_ITCH('S', 12);
    char code{};
    template <class V>
    void visit(V&& v) {
        v(11, code);
    }
};
struct StockDirectory {
    TITAN_ITCH('R', 39);
    Stock stock{};
    char market_category{};
    char financial_status{};
    std::uint32_t round_lot{};
    char round_lots_only{};
    char classification{};
    Alpha2 sub_type{};
    char authenticity{};
    char short_sale_threshold{};
    char ipo_flag{};
    char luld_tier{};
    char etp_flag{};
    std::uint32_t etp_leverage{};
    char inverse{};
    template <class V>
    void visit(V&& v) {
        v(11, stock);
        v(19, market_category);
        v(20, financial_status);
        v(21, round_lot);
        v(25, round_lots_only);
        v(26, classification);
        v(27, sub_type);
        v(29, authenticity);
        v(30, short_sale_threshold);
        v(31, ipo_flag);
        v(32, luld_tier);
        v(33, etp_flag);
        v(34, etp_leverage);
        v(38, inverse);
    }
};
struct TradingAction {
    TITAN_ITCH('H', 25);
    Stock stock{};
    char state{};
    char reserved{};
    Alpha4 reason{};
    template <class V>
    void visit(V&& v) {
        v(11, stock);
        v(19, state);
        v(20, reserved);
        v(21, reason);
    }
};
struct RegSho {
    TITAN_ITCH('Y', 20);
    Stock stock{};
    char action{};
    template <class V>
    void visit(V&& v) {
        v(11, stock);
        v(19, action);
    }
};
struct MarketParticipantPosition {
    TITAN_ITCH('L', 26);
    Alpha4 mpid{};
    Stock stock{};
    char primary{};
    char mode{};
    char state{};
    template <class V>
    void visit(V&& v) {
        v(11, mpid);
        v(15, stock);
        v(23, primary);
        v(24, mode);
        v(25, state);
    }
};
struct MwcbDecline {
    TITAN_ITCH('V', 35);
    std::uint64_t level1{};  // Price(8)
    std::uint64_t level2{};
    std::uint64_t level3{};
    template <class V>
    void visit(V&& v) {
        v(11, level1);
        v(19, level2);
        v(27, level3);
    }
};
struct MwcbStatus {
    TITAN_ITCH('W', 12);
    char level{};
    template <class V>
    void visit(V&& v) {
        v(11, level);
    }
};
struct IpoQuotingPeriod {
    TITAN_ITCH('K', 28);
    Stock stock{};
    std::uint32_t release_time{};  // seconds since midnight
    char qualifier{};
    std::uint32_t price{};
    template <class V>
    void visit(V&& v) {
        v(11, stock);
        v(19, release_time);
        v(23, qualifier);
        v(24, price);
    }
};
struct LuldCollar {
    TITAN_ITCH('J', 35);
    Stock stock{};
    std::uint32_t reference{};
    std::uint32_t upper{};
    std::uint32_t lower{};
    std::uint32_t extension{};
    template <class V>
    void visit(V&& v) {
        v(11, stock);
        v(19, reference);
        v(23, upper);
        v(27, lower);
        v(31, extension);
    }
};
struct OperationalHalt {
    TITAN_ITCH('h', 21);
    Stock stock{};
    char market{};
    char action{};
    template <class V>
    void visit(V&& v) {
        v(11, stock);
        v(19, market);
        v(20, action);
    }
};
struct AddOrder {
    TITAN_ITCH('A', 36);
    OrderRef ref{};
    char side{};
    std::uint32_t shares{};
    Stock stock{};
    std::uint32_t price{};
    template <class V>
    void visit(V&& v) {
        v(11, ref);
        v(19, side);
        v(20, shares);
        v(24, stock);
        v(32, price);
    }
};
struct AddOrderMpid {
    TITAN_ITCH('F', 40);
    OrderRef ref{};
    char side{};
    std::uint32_t shares{};
    Stock stock{};
    std::uint32_t price{};
    Alpha4 mpid{};
    template <class V>
    void visit(V&& v) {
        v(11, ref);
        v(19, side);
        v(20, shares);
        v(24, stock);
        v(32, price);
        v(36, mpid);
    }
};
struct OrderExecuted {
    TITAN_ITCH('E', 31);
    OrderRef ref{};
    std::uint32_t shares{};
    std::uint64_t match{};
    template <class V>
    void visit(V&& v) {
        v(11, ref);
        v(19, shares);
        v(23, match);
    }
};
struct OrderExecutedPrice {
    TITAN_ITCH('C', 36);
    OrderRef ref{};
    std::uint32_t shares{};
    std::uint64_t match{};
    char printable{};
    std::uint32_t price{};
    template <class V>
    void visit(V&& v) {
        v(11, ref);
        v(19, shares);
        v(23, match);
        v(31, printable);
        v(32, price);
    }
};
struct OrderCancel {
    TITAN_ITCH('X', 23);
    OrderRef ref{};
    std::uint32_t shares{};
    template <class V>
    void visit(V&& v) {
        v(11, ref);
        v(19, shares);
    }
};
struct OrderDelete {
    TITAN_ITCH('D', 19);
    OrderRef ref{};
    template <class V>
    void visit(V&& v) {
        v(11, ref);
    }
};
struct OrderReplace {
    TITAN_ITCH('U', 35);
    OrderRef ref{};
    OrderRef new_ref{};
    std::uint32_t shares{};
    std::uint32_t price{};
    template <class V>
    void visit(V&& v) {
        v(11, ref);
        v(19, new_ref);
        v(27, shares);
        v(31, price);
    }
};
struct Trade {
    TITAN_ITCH('P', 44);
    OrderRef ref{};
    char side{};
    std::uint32_t shares{};
    Stock stock{};
    std::uint32_t price{};
    std::uint64_t match{};
    template <class V>
    void visit(V&& v) {
        v(11, ref);
        v(19, side);
        v(20, shares);
        v(24, stock);
        v(32, price);
        v(36, match);
    }
};
struct CrossTrade {
    TITAN_ITCH('Q', 40);
    std::uint64_t shares{};
    Stock stock{};
    std::uint32_t price{};
    std::uint64_t match{};
    char cross_type{};
    template <class V>
    void visit(V&& v) {
        v(11, shares);
        v(19, stock);
        v(27, price);
        v(31, match);
        v(39, cross_type);
    }
};
struct BrokenTrade {
    TITAN_ITCH('B', 19);
    std::uint64_t match{};
    template <class V>
    void visit(V&& v) {
        v(11, match);
    }
};
struct NetOrderImbalance {
    TITAN_ITCH('I', 50);
    std::uint64_t paired{};
    std::uint64_t imbalance{};
    char direction{};
    Stock stock{};
    std::uint32_t far_price{};
    std::uint32_t near_price{};
    std::uint32_t reference{};
    char cross_type{};
    char variation{};
    template <class V>
    void visit(V&& v) {
        v(11, paired);
        v(19, imbalance);
        v(27, direction);
        v(28, stock);
        v(36, far_price);
        v(40, near_price);
        v(44, reference);
        v(48, cross_type);
        v(49, variation);
    }
};
struct RetailInterest {
    TITAN_ITCH('N', 20);
    Stock stock{};
    char flag{};
    template <class V>
    void visit(V&& v) {
        v(11, stock);
        v(19, flag);
    }
};
struct DirectListing {
    TITAN_ITCH('O', 48);
    Stock stock{};
    char eligible{};
    std::uint32_t min_price{};
    std::uint32_t max_price{};
    std::uint32_t near_price{};
    std::uint64_t near_time{};
    std::uint32_t lower_collar{};
    std::uint32_t upper_collar{};
    template <class V>
    void visit(V&& v) {
        v(11, stock);
        v(19, eligible);
        v(20, min_price);
        v(24, max_price);
        v(28, near_price);
        v(32, near_time);
        v(40, lower_collar);
        v(44, upper_collar);
    }
};

#undef TITAN_ITCH

template <class F>
constexpr void for_each_type(F&& f) {
    f.template operator()<SystemEvent>();
    f.template operator()<StockDirectory>();
    f.template operator()<TradingAction>();
    f.template operator()<RegSho>();
    f.template operator()<MarketParticipantPosition>();
    f.template operator()<MwcbDecline>();
    f.template operator()<MwcbStatus>();
    f.template operator()<IpoQuotingPeriod>();
    f.template operator()<LuldCollar>();
    f.template operator()<OperationalHalt>();
    f.template operator()<AddOrder>();
    f.template operator()<AddOrderMpid>();
    f.template operator()<OrderExecuted>();
    f.template operator()<OrderExecutedPrice>();
    f.template operator()<OrderCancel>();
    f.template operator()<OrderDelete>();
    f.template operator()<OrderReplace>();
    f.template operator()<Trade>();
    f.template operator()<CrossTrade>();
    f.template operator()<BrokenTrade>();
    f.template operator()<NetOrderImbalance>();
    f.template operator()<RetailInterest>();
    f.template operator()<DirectListing>();
}

inline std::string_view trimmed(const Stock& s) {
    std::string_view v(s.data(), s.size());
    while (!v.empty() && v.back() == ' ') v.remove_suffix(1);
    return v;
}

}  // namespace titan::itch
