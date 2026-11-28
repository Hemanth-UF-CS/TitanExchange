#pragma once

#include <list>
#include <map>
#include <unordered_map>

#include "titan/marketdata/itch/book_builder.hpp"

namespace titan::itch {

// std::map / std::list / std::unordered_map twin of BookBuilder, used as test oracle and as the
// benchmark baseline. Produces the same digest.
class ReferenceBuilder {
  public:
    void on(const AddOrder& m) { add(m.h, m.ref, m.side, m.shares, m.stock, m.price); }
    void on(const AddOrderMpid& m) { add(m.h, m.ref, m.side, m.shares, m.stock, m.price); }
    void on(const OrderExecuted& m);
    void on(const OrderExecutedPrice& m);
    void on(const OrderCancel& m) { reduce(m.h, m.ref, m.shares); }
    void on(const OrderDelete& m);
    void on(const OrderReplace& m);
    void on(const Trade& m);
    void on(const CrossTrade& m);
    void on(const BrokenTrade& m);
    void on(const StockDirectory& m);
    void on(const TradingAction& m);
    void on(const SystemEvent& m);
    template <class M>
    void on(const M& m) {
        tick(m.h);
    }

    [[nodiscard]] const FeedState& feed() const noexcept { return feed_; }
    [[nodiscard]] std::size_t open_orders() const noexcept { return orders_.size(); }
    [[nodiscard]] std::uint64_t digest() const;

  private:
    struct Order {
        OrderRef ref;
        std::uint32_t shares;
    };
    using Queue = std::list<Order>;
    struct Book {
        std::map<std::uint32_t, Queue> bids;
        std::map<std::uint32_t, Queue> asks;
    };
    struct Where {
        std::uint16_t locate;
        char side;
        std::uint32_t price;
        Queue::iterator it;
    };
    using OrderMap = std::unordered_map<OrderRef, Where>;

    void tick(const Header& h) {
        feed_.anomalies.time_regression += h.timestamp < feed_.last_timestamp;
        feed_.last_timestamp = h.timestamp;
    }
    void add(const Header& h, OrderRef ref, char side, std::uint32_t shares, const Stock& stock,
             std::uint32_t price);
    std::uint32_t reduce(const Header& h, OrderRef ref, std::uint32_t shares);  // price, 0 = no
    OrderMap::iterator owned(const Header& h, OrderRef ref);
    void remove(OrderMap::iterator it);
    void insert(std::uint16_t locate, OrderRef ref, char side, std::uint32_t shares,
                std::uint32_t price);

    OrderMap orders_;
    std::map<std::uint16_t, Book> books_;
    std::map<std::uint16_t, InstrumentStats> stats_;
    FeedState feed_;
};

}  // namespace titan::itch
