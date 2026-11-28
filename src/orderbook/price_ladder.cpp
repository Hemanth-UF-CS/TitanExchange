#include "titan/orderbook/price_ladder.hpp"

namespace titan {

namespace {
// Where the touch is placed after a re-centre: 1/4 of the window is left for the price to improve,
// 3/4 covers depth behind it.
constexpr std::uint32_t kHeadroomDiv = 4;
constexpr std::uint32_t kMinMisses = 32;

std::int64_t floor_to(std::int64_t v, std::int64_t step) {
    const std::int64_t r = v % step;
    return r < 0 ? v - r - step : v - r;
}
}  // namespace

Level& PriceLadder::create_outside(std::int64_t key) {
    if (const auto it = sparse_lower(key); it != sparse_.end() && it->key == key) return it->level;

    if (key % tick_ != 0) {
        // Off the grid: can never be dense, so moving the window is pointless.
    } else if (dense_count_ == 0) {
        // Nothing to lose by moving an empty window.
        const std::int64_t top = sparse_.empty() ? key : std::max(key, sparse_.back().key);
        rebase(top);
    } else if (++misses_ > kMinMisses + level_count() / 4) {
        misses_ = 0;
        const std::int64_t top =
            std::max({dense_key(best_), key, sparse_.empty() ? key : sparse_.back().key});
        // Moving only helps if the touch has actually left the middle of the window. Misses caused
        // by deep or off-grid orders would otherwise trigger pointless rebuilds.
        const std::int64_t off = (top - base_) / tick_;
        if (off < window_ / 4 || off >= window_) rebase(top);
    }

    if (const std::int32_t i = dense_index(key); i >= 0) return touch_dense(i);
    return sparse_.insert(sparse_lower(key), Sparse{key, Level{}})->level;
}

void PriceLadder::rebase(std::int64_t top_key) {
    // Merge both stores into scratch in ascending order, then deal them out again.
    scratch_.clear();
    for (const Sparse& s : sparse_) scratch_.push_back(s);
    for (std::int32_t i = best_; i >= 0; i = bits_.below(static_cast<std::uint32_t>(i))) {
        scratch_.push_back({dense_key(i), levels_[static_cast<std::size_t>(i)]});
    }
    std::sort(scratch_.begin(), scratch_.end(),
              [](const Sparse& a, const Sparse& b) { return a.key < b.key; });

    while (best_ >= 0) remove_dense(best_);
    sparse_.clear();

    const std::int64_t below_top = std::int64_t{window_ - window_ / kHeadroomDiv} * tick_;
    base_ = floor_to(top_key, tick_) - below_top;
    for (const Sparse& s : scratch_) {
        if (const std::int32_t i = dense_index(s.key); i >= 0) {
            touch_dense(i) = s.level;
        } else {
            sparse_.push_back(s);
        }
    }
    ++rebases_;
}

bool PriceLadder::valid() const {
    for (std::size_t i = 0; i < sparse_.size(); ++i) {
        if (i > 0 && sparse_[i - 1].key >= sparse_[i].key) return false;
        if (dense_index(sparse_[i].key) >= 0) return false;
        if (sparse_[i].level.orders == 0) return false;
    }
    std::uint32_t seen = 0;
    for (std::int32_t i = bits_.highest(); i >= 0; i = bits_.below(static_cast<std::uint32_t>(i))) {
        if (levels_[static_cast<std::size_t>(i)].orders == 0) return false;
        ++seen;
    }
    return seen == dense_count_ && best_ == bits_.highest();
}

}  // namespace titan
