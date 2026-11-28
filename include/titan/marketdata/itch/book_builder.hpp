#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "titan/core/hash.hpp"
#include "titan/marketdata/itch/codec.hpp"
#include "titan/orderbook/book_types.hpp"
#include "titan/orderbook/order_index.hpp"
#include "titan/orderbook/order_pool.hpp"
#include "titan/orderbook/price_ladder.hpp"

namespace titan::itch {

// Things a correct feed never does. A message that triggers one is counted and not applied, so a
// single bad message cannot corrupt unrelated orders.
struct Anomalies {
    std::uint64_t unknown_order{0};
    std::uint64_t duplicate_ref{0};
    std::uint64_t zero_shares{0};
    std::uint64_t zero_price{0};
    std::uint64_t over_reduction{0};   // execute or cancel more than remains
    std::uint64_t locate_mismatch{0};  // order belongs to another instrument
    std::uint64_t time_regression{0};  // applied anyway, only counted
    std::uint64_t capacity{0};         // order store full, book no longer complete

    [[nodiscard]] std::uint64_t total() const noexcept {
        return unknown_order + duplicate_ref + zero_shares + zero_price + over_reduction +
               locate_mismatch + time_regression + capacity;
    }
    bool operator==(const Anomalies&) const = default;
};

struct InstrumentStats {
    Stock stock{{' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '}};
    char trading_state{' '};      // last H message
    char operational_halt{' '};   // last h message for market Q
    std::uint64_t executions{0};  // E and printable C
    std::uint64_t volume{0};      // E, printable C, P
    std::uint64_t cross_volume{0};
    std::uint32_t last_price{0};
};

// Feed-wide accounting common to both builders.
struct FeedState {
    Anomalies anomalies;
    std::uint64_t last_timestamp{0};
    std::uint64_t broken_trades{0};
    char system_event{' '};
    std::uint64_t digest_extra(StateHash& h) const;
};

// Reconstructs displayed books from order-by-order messages. There is no matching here: the feed
// reports what happened and the builder applies it.
class BookBuilder {
  public:
    struct Config {
        std::uint32_t max_orders{1U << 21};  // 64 MiB of nodes plus a 64 MiB index
        PriceLadder::Config ladder{100, 256, 8};
    };

    BookBuilder() : BookBuilder(Config{}) {}
    explicit BookBuilder(const Config& cfg)
        : cfg_(cfg),
          pool_(cfg.max_orders),
          index_(cfg.max_orders),
          books_(kLocates),
          stats_(kLocates) {}

    void on(const AddOrder& m) { add(m.h, m.ref, m.side, m.shares, m.stock, m.price); }
    void on(const AddOrderMpid& m) { add(m.h, m.ref, m.side, m.shares, m.stock, m.price); }
    void on(const OrderExecuted& m) {
        if (reduce(m.h, m.ref, m.shares)) print(m.h.locate, m.shares, reduced_price_, true);
    }
    void on(const OrderExecutedPrice& m) {
        if (reduce(m.h, m.ref, m.shares) && m.printable == 'Y') {
            print(m.h.locate, m.shares, m.price, true);
        }
    }
    void on(const OrderCancel& m) { reduce(m.h, m.ref, m.shares); }
    void on(const OrderDelete& m) {
        tick(m.h);
        if (const Slot s = owned(m.h, m.ref); s != kNil) remove(s);
    }
    void on(const OrderReplace& m);
    void on(const Trade& m) {
        tick(m.h);
        print(m.h.locate, m.shares, m.price, false);
    }
    void on(const CrossTrade& m) {
        tick(m.h);
        InstrumentStats& s = stats_[m.h.locate];
        s.cross_volume += m.shares;
        if (m.shares != 0) s.last_price = m.price;
    }
    void on(const BrokenTrade& m) {
        tick(m.h);
        ++feed_.broken_trades;
    }
    void on(const StockDirectory& m) {
        tick(m.h);
        stats_[m.h.locate].stock = m.stock;
    }
    void on(const TradingAction& m) {
        tick(m.h);
        stats_[m.h.locate].trading_state = m.state;
    }
    void on(const OperationalHalt& m) {
        tick(m.h);
        if (m.market == 'Q') stats_[m.h.locate].operational_halt = m.action;
    }
    void on(const SystemEvent& m) {
        tick(m.h);
        feed_.system_event = m.code;
    }
    // Decoded and checked, but they do not affect the book.
    template <class M>
    void on(const M& m) {
        tick(m.h);
    }

    [[nodiscard]] std::optional<LevelView> best(std::uint16_t locate, Side s) const;
    [[nodiscard]] std::vector<LevelView> depth(std::uint16_t locate, Side s, std::size_t n) const;
    [[nodiscard]] const InstrumentStats& stats(std::uint16_t locate) const {
        return stats_[locate];
    }
    [[nodiscard]] const FeedState& feed() const noexcept { return feed_; }
    [[nodiscard]] std::uint32_t open_orders() const noexcept { return pool_.in_use(); }
    [[nodiscard]] std::uint32_t peak_orders() const noexcept { return peak_; }
    [[nodiscard]] std::size_t active_books() const noexcept { return active_; }
    [[nodiscard]] std::size_t bytes() const noexcept;
    [[nodiscard]] std::uint64_t rebases() const noexcept;
    // Books with best bid >= best ask right now.
    [[nodiscard]] std::size_t crossed_books() const;
    // Canonical digest of every book, order by order, plus per-instrument statistics.
    [[nodiscard]] std::uint64_t digest() const;

    static constexpr std::size_t kLocates = 65536;

  private:
    struct Pair {
        explicit Pair(const PriceLadder::Config& c) : bids(Side::Buy, c), asks(Side::Sell, c) {}
        PriceLadder bids;
        PriceLadder asks;
        PriceLadder& side(Side s) noexcept { return s == Side::Buy ? bids : asks; }
        [[nodiscard]] const PriceLadder& side(Side s) const noexcept {
            return s == Side::Buy ? bids : asks;
        }
    };

    void tick(const Header& h) noexcept {
        feed_.anomalies.time_regression += h.timestamp < feed_.last_timestamp;
        feed_.last_timestamp = h.timestamp;
    }
    void add(const Header& h, OrderRef ref, char side, std::uint32_t shares, const Stock& stock,
             std::uint32_t price);
    bool reduce(const Header& h, OrderRef ref, std::uint32_t shares);
    Slot owned(const Header& h, OrderRef ref) noexcept;
    void insert(std::uint16_t locate, OrderRef ref, Side side, Qty shares, Price price);
    void remove(Slot s) noexcept;
    void print(std::uint16_t locate, std::uint32_t shares, std::uint32_t price,
               bool exec) noexcept {
        InstrumentStats& s = stats_[locate];
        s.volume += shares;
        s.executions += exec;
        s.last_price = price;
    }
    Pair& book(std::uint16_t locate) {
        auto& p = books_[locate];
        if (TITAN_UNLIKELY(!p)) {
            p = std::make_unique<Pair>(cfg_.ladder);
            ++active_;
        }
        return *p;
    }

    Config cfg_;
    OrderPool pool_;
    OrderIndex index_;
    std::vector<std::unique_ptr<Pair>> books_;
    std::vector<InstrumentStats> stats_;
    FeedState feed_;
    std::uint32_t reduced_price_{0};
    std::uint32_t peak_{0};
    std::size_t active_{0};
};

}  // namespace titan::itch
