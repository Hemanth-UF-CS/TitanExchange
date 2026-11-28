#pragma once

#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

#include "titan/orderbook/book_types.hpp"

namespace titan {

// The obvious implementation: std::map of price to std::list of orders. It is the oracle for
// differential tests, so it favours being easy to check by eye over everything else.
class ReferenceBook {
  public:
    ReferenceBook() = default;

    template <BookListener L>
    SubmitResult submit(const IncomingOrder& in, L& listener) {
        if (in.tif == Tif::Fok && !fok_can_fill(in)) return {Outcome::FokKilled, in.qty};

        Qty leaves = in.qty;
        while (leaves > 0) {
            Queue* q = best_queue(opposite(in.side));
            if (q == nullptr) break;
            Order& maker = q->front();
            if (in.type == OrdType::Limit && !crosses(in.side, in.price, maker.price)) break;

            if (maker.client == in.client && in.stp != StpPolicy::None) {
                const RestingOrder victim = maker;
                if (in.stp != StpPolicy::CancelNewest) {
                    erase(victim.id);
                    listener.on_stp_cancel(victim);
                }
                if (in.stp != StpPolicy::CancelOldest) return {Outcome::StpKilled, leaves};
                continue;
            }

            const Qty traded = leaves < maker.qty ? leaves : maker.qty;
            leaves -= traded;
            maker.qty -= traded;
            const Fill fill{maker.id, maker.client, maker.price, traded, maker.qty, leaves};
            if (maker.qty == 0) erase(maker.id);
            listener.on_fill(fill);
        }

        if (leaves == 0) return {Outcome::Filled, 0};
        if (in.type == OrdType::Market || in.tif != Tif::Day) {
            return {Outcome::RemainderKilled, leaves};
        }
        rest({in.id, in.client, in.side, in.price, leaves});
        return {Outcome::Rested, leaves};
    }

    // Appends to the back of its queue without matching. Used by submit and by snapshot restore.
    void rest(const RestingOrder& o);
    // Same handle interface as FlatBook, here simply the id.
    using Handle = OrderId;
    static constexpr Handle kNoOrder{~0ULL};
    [[nodiscard]] Handle locate(OrderId id) const {
        return index_.contains(raw(id)) ? id : kNoOrder;
    }
    [[nodiscard]] RestingOrder at(Handle h) const { return *find(h); }
    RestingOrder cancel_at(Handle h) { return *cancel(h); }
    bool reduce_at(Handle h, Qty qty) { return reduce_to(h, qty); }

    std::optional<RestingOrder> cancel(OrderId id);
    // Shrinks an order in place, keeping queue priority. `qty` must be in (0, current].
    bool reduce_to(OrderId id, Qty qty);

    [[nodiscard]] std::optional<RestingOrder> find(OrderId id) const;
    [[nodiscard]] std::optional<Price> best(Side s) const;
    [[nodiscard]] std::size_t order_count() const noexcept { return index_.size(); }
    [[nodiscard]] std::vector<LevelView> depth(Side s, std::size_t max_levels) const;

    // Best price first, FIFO within a price.
    template <class F>
    void for_each(Side s, F&& f) const {
        if (s == Side::Buy) {
            for (auto it = bids_.rbegin(); it != bids_.rend(); ++it)
                for (const auto& o : it->second) f(o);
        } else {
            for (const auto& [p, q] : asks_)
                for (const auto& o : q) f(o);
        }
    }

  private:
    using Order = RestingOrder;
    using Queue = std::list<Order>;
    using Levels = std::map<Price, Queue>;

    Levels& levels(Side s) noexcept { return s == Side::Buy ? bids_ : asks_; }
    [[nodiscard]] const Levels& levels(Side s) const noexcept {
        return s == Side::Buy ? bids_ : asks_;
    }
    Queue* best_queue(Side s);
    void erase(OrderId id);
    [[nodiscard]] bool fok_can_fill(const IncomingOrder& in) const;

    Levels bids_;
    Levels asks_;
    std::unordered_map<std::uint64_t, Queue::iterator> index_;
};

}  // namespace titan
