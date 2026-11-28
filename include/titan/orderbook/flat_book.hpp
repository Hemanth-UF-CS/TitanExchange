#pragma once

#include <optional>
#include <vector>

#include "titan/core/platform.hpp"
#include "titan/orderbook/book_types.hpp"
#include "titan/orderbook/order_index.hpp"
#include "titan/orderbook/order_pool.hpp"
#include "titan/orderbook/price_ladder.hpp"

namespace titan {

// Node pool and id index, shared by every book of an engine so that memory is bounded by the total
// number of open orders rather than by the worst case of each instrument.
struct BookStorage {
    explicit BookStorage(std::uint32_t max_orders) : pool(max_orders), index(max_orders) {}
    OrderPool pool;
    OrderIndex index;
};

// Optimized book: intrusive FIFO queues over pooled nodes, direct-indexed price levels, O(1)
// cancel by id. Behaves identically to ReferenceBook.
class FlatBook {
  public:
    FlatBook(BookStorage& storage, SymbolId symbol, const PriceLadder::Config& cfg)
        : st_(&storage), symbol_(symbol), bids_(Side::Buy, cfg), asks_(Side::Sell, cfg) {}

    // Precondition: the pool has a free slot if the order may rest.
    template <BookListener L>
    SubmitResult submit(const IncomingOrder& in, L& listener) {
        if (TITAN_UNLIKELY(in.tif == Tif::Fok) && !fok_can_fill(in)) {
            return {Outcome::FokKilled, in.qty};
        }

        OrderPool& pool = st_->pool;
        PriceLadder& book = ladder(opposite(in.side));
        Qty leaves = in.qty;

        while (leaves > 0) {
            Level* level = book.best();
            if (level == nullptr) break;
            const Slot slot = level->head;
            OrderNode& maker = pool[slot];
            if (in.type == OrdType::Limit && !crosses(in.side, in.price, maker.price)) break;

            if (TITAN_UNLIKELY(maker.client == in.client) && in.stp != StpPolicy::None) {
                if (in.stp != StpPolicy::CancelNewest) {
                    const RestingOrder victim = view(maker);
                    unlink_head(book, *level, slot);
                    listener.on_stp_cancel(victim);
                }
                if (in.stp != StpPolicy::CancelOldest) return {Outcome::StpKilled, leaves};
                continue;
            }

            const Qty traded = leaves < maker.qty ? leaves : maker.qty;
            leaves -= traded;
            maker.qty -= traded;
            level->qty -= traded;
            const Fill fill{maker.id, maker.client, maker.price, traded, maker.qty, leaves};
            if (maker.qty == 0) unlink_head(book, *level, slot);
            listener.on_fill(fill);
        }

        if (leaves == 0) return {Outcome::Filled, 0};
        if (in.type == OrdType::Market || in.tif != Tif::Day) {
            return {Outcome::RemainderKilled, leaves};
        }
        rest({in.id, in.client, in.side, in.price, leaves});
        return {Outcome::Rested, leaves};
    }

    void rest(const RestingOrder& o);

    // Located orders. A handle is valid until the order leaves the book; using one lets callers
    // look at an order and then act on it with a single index probe.
    using Handle = Slot;
    static constexpr Handle kNoOrder = kNil;
    [[nodiscard]] Handle locate(OrderId id) const noexcept { return lookup(id); }
    [[nodiscard]] RestingOrder at(Handle h) const noexcept { return view(st_->pool[h]); }
    RestingOrder cancel_at(Handle h) noexcept;
    // Keeps queue position. False unless 0 < qty <= current.
    bool reduce_at(Handle h, Qty qty) noexcept;

    std::optional<RestingOrder> cancel(OrderId id) noexcept;
    bool reduce_to(OrderId id, Qty qty) noexcept;

    [[nodiscard]] std::optional<RestingOrder> find(OrderId id) const noexcept;
    [[nodiscard]] std::optional<Price> best(Side s) const noexcept {
        const PriceLadder& l = ladder(s);
        if (l.empty()) return std::nullopt;
        return l.best_price();
    }
    [[nodiscard]] std::size_t order_count() const noexcept { return count_; }
    [[nodiscard]] std::vector<LevelView> depth(Side s, std::size_t max_levels) const;

    template <class F>
    void for_each(Side s, F&& f) const {
        ladder(s).for_each([&](Price, const Level& level) {
            for (Slot i = level.head; i != kNil; i = st_->pool[i].next) f(view(st_->pool[i]));
            return true;
        });
    }

    // Walks every structure and checks they agree. Test support.
    [[nodiscard]] bool valid() const;
    [[nodiscard]] const PriceLadder& ladder(Side s) const noexcept {
        return s == Side::Buy ? bids_ : asks_;
    }
    [[nodiscard]] std::size_t bytes() const noexcept { return bids_.bytes() + asks_.bytes(); }

  private:
    PriceLadder& ladder(Side s) noexcept { return s == Side::Buy ? bids_ : asks_; }
    static RestingOrder view(const OrderNode& n) noexcept {
        return {n.id, n.client, n.side, n.price, n.qty};
    }

    void unlink_head(PriceLadder& book, Level& level, Slot slot) noexcept {
        OrderNode& n = st_->pool[slot];
        level.head = n.next;
        --level.orders;
        level.qty -= n.qty;
        if (level.head != kNil) {
            st_->pool[level.head].prev = kNil;
        } else {
            book.remove_best();
        }
        st_->index.erase(n.id);
        st_->pool.release(slot);
        --count_;
    }

    [[nodiscard]] Slot lookup(OrderId id) const noexcept {
        const Slot s = st_->index.find(id);
        return s != kNil && st_->pool[s].symbol == symbol_ ? s : kNil;
    }
    [[nodiscard]] bool fok_can_fill(const IncomingOrder& in) const;

    BookStorage* st_;
    SymbolId symbol_;
    std::uint32_t count_{0};
    PriceLadder bids_;
    PriceLadder asks_;
};

}  // namespace titan
