#pragma once

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <memory>
#include <vector>

#include "titan/core/platform.hpp"
#include "titan/core/types.hpp"
#include "titan/orderbook/level_bitmap.hpp"
#include "titan/orderbook/order_pool.hpp"

namespace titan {

struct Level {
    Slot head{kNil};
    Slot tail{kNil};
    std::uint32_t orders{0};
    std::uint32_t reserved{0};
    QtySum qty{0};
};
static_assert(sizeof(Level) == 24);

// Price levels for one side of one book.
//
// A dense window of `window` ticks is addressed directly by price; whatever does not fit (far from
// the touch, or not on the tick grid) goes to a vector sorted by price. Prices are folded into a
// "key" that grows towards the touch, key = price for bids and -price for asks, so both sides run
// the same code and the best level is always the highest key.
//
// A price lives in exactly one of the two stores. When the touch wanders away from the window the
// ladder re-centres, at most once per O(levels) misses, so the cost amortizes to a constant.
class PriceLadder {
  public:
    struct Config {
        std::int32_t tick{1};
        std::uint32_t window{4096};        // power of two, 64..262144
        std::uint32_t sparse_reserve{64};  // levels preallocated outside the window
    };

    PriceLadder(Side side, const Config& cfg)
        : sign_(side == Side::Buy ? 1 : -1),
          tick_(cfg.tick),
          window_(cfg.window),
          levels_(std::make_unique<Level[]>(cfg.window)),
          bits_(cfg.window) {
        assert(cfg.tick > 0);
        assert(cfg.window >= 64 && (cfg.window & (cfg.window - 1)) == 0);
        sparse_.reserve(cfg.sparse_reserve);
        scratch_.reserve(cfg.sparse_reserve);
    }

    [[nodiscard]] bool empty() const noexcept { return best_ < 0 && sparse_.empty(); }
    [[nodiscard]] std::size_t level_count() const noexcept { return dense_count_ + sparse_.size(); }

    [[nodiscard]] Level* find(Price p) noexcept {
        const std::int64_t key = key_of(p);
        if (const std::int32_t i = dense_index(key); i >= 0) {
            return bits_.test(static_cast<std::uint32_t>(i)) ? &levels_[static_cast<std::size_t>(i)]
                                                             : nullptr;
        }
        const auto it = sparse_lower(key);
        return it != sparse_.end() && it->key == key ? &it->level : nullptr;
    }

    Level& find_or_create(Price p) {
        const std::int64_t key = key_of(p);
        if (const std::int32_t i = dense_index(key); TITAN_LIKELY(i >= 0)) {
            return touch_dense(i);
        }
        return create_outside(key);
    }

    // The level at p must exist and be empty of orders.
    void remove(Price p) noexcept {
        const std::int64_t key = key_of(p);
        if (const std::int32_t i = dense_index(key); i >= 0) {
            remove_dense(i);
            return;
        }
        const auto it = sparse_lower(key);
        assert(it != sparse_.end() && it->key == key);
        sparse_.erase(it);
    }

    // Best level, or nullptr. The pointer is invalidated by find_or_create and remove.
    [[nodiscard]] Level* best() noexcept {
        if (TITAN_LIKELY(sparse_.empty() ||
                         (best_ >= 0 && dense_key(best_) > sparse_.back().key))) {
            return best_ < 0 ? nullptr : &levels_[static_cast<std::size_t>(best_)];
        }
        return &sparse_.back().level;
    }
    // Only valid when !empty().
    [[nodiscard]] Price best_price() const noexcept {
        std::int64_t key = best_ >= 0 ? dense_key(best_) : sparse_.back().key;
        if (best_ >= 0 && !sparse_.empty()) key = std::max(key, sparse_.back().key);
        return price_of(key);
    }
    void remove_best() noexcept {
        if (sparse_.empty() || (best_ >= 0 && dense_key(best_) > sparse_.back().key)) {
            remove_dense(best_);
        } else {
            sparse_.pop_back();
        }
    }

    // Visits (Price, const Level&) best to worst until f returns false.
    template <class F>
    void for_each(F&& f) const {
        std::int32_t d = best_;
        std::size_t s = sparse_.size();
        while (d >= 0 || s > 0) {
            if (s == 0 || (d >= 0 && dense_key(d) > sparse_[s - 1].key)) {
                if (!f(price_of(dense_key(d)), levels_[static_cast<std::size_t>(d)])) return;
                d = bits_.below(static_cast<std::uint32_t>(d));
            } else {
                --s;
                if (!f(price_of(sparse_[s].key), sparse_[s].level)) return;
            }
        }
    }

    [[nodiscard]] std::uint64_t rebases() const noexcept { return rebases_; }
    [[nodiscard]] std::size_t sparse_count() const noexcept { return sparse_.size(); }
    [[nodiscard]] std::size_t bytes() const noexcept {
        return window_ * sizeof(Level) +
               (sparse_.capacity() + scratch_.capacity()) * sizeof(Sparse);
    }

    // Structural self-check for tests: ordering, disjointness, cached best.
    [[nodiscard]] bool valid() const;

  private:
    struct Sparse {
        std::int64_t key;
        Level level;
    };
    using SparseVec = std::vector<Sparse>;

    [[nodiscard]] std::int64_t key_of(Price p) const noexcept { return sign_ * std::int64_t{p.v}; }
    [[nodiscard]] Price price_of(std::int64_t key) const noexcept {
        return Price{static_cast<std::int32_t>(sign_ * key)};
    }
    [[nodiscard]] std::int64_t dense_key(std::int32_t i) const noexcept {
        return base_ + std::int64_t{i} * tick_;
    }
    // Window position of key, or -1 if it belongs in the sparse store.
    [[nodiscard]] std::int32_t dense_index(std::int64_t key) const noexcept {
        const std::int64_t off = key - base_;
        if (off < 0 || off >= std::int64_t{window_} * tick_) return -1;
        const auto u = static_cast<std::uint32_t>(off);
        const auto t = static_cast<std::uint32_t>(tick_);
        const std::uint32_t i = u / t;
        return i * t == u ? static_cast<std::int32_t>(i) : -1;
    }

    SparseVec::iterator sparse_lower(std::int64_t key) noexcept {
        return std::lower_bound(sparse_.begin(), sparse_.end(), key,
                                [](const Sparse& s, std::int64_t k) { return s.key < k; });
    }

    Level& touch_dense(std::int32_t i) noexcept {
        const auto u = static_cast<std::uint32_t>(i);
        if (!bits_.test(u)) {
            bits_.set(u);
            ++dense_count_;
            if (i > best_) best_ = i;
        }
        return levels_[u];
    }

    void remove_dense(std::int32_t i) noexcept {
        const auto u = static_cast<std::uint32_t>(i);
        assert(bits_.test(u));
        levels_[u] = Level{};
        bits_.clear(u);
        --dense_count_;
        if (i == best_) best_ = bits_.below(u);
    }

    Level& create_outside(std::int64_t key);
    void rebase(std::int64_t top_key);

    std::int64_t sign_;
    std::int64_t base_{0};
    std::int32_t tick_;
    std::uint32_t window_;
    std::int32_t best_{LevelBitmap::kNone};
    std::uint32_t dense_count_{0};
    std::uint32_t misses_{0};
    std::uint64_t rebases_{0};
    std::unique_ptr<Level[]> levels_;
    LevelBitmap bits_;
    SparseVec sparse_;  // ascending by key, so the best sparse level is at the back
    SparseVec scratch_;
};

}  // namespace titan
