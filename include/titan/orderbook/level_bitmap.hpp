#pragma once

#include <bit>
#include <cassert>
#include <cstdint>
#include <vector>

namespace titan {

// Three-level 64-ary bitmap over up to 64^3 positions. Finding the highest set bit, or the next
// one below a position, takes at most five word loads regardless of how sparse the set is.
class LevelBitmap {
  public:
    static constexpr std::uint32_t kMaxBits = 64 * 64 * 64;
    static constexpr std::int32_t kNone = -1;

    explicit LevelBitmap(std::uint32_t bits)
        : l0_((bits + 63) / 64, 0), l1_((l0_.size() + 63) / 64, 0) {
        assert(bits > 0 && bits <= kMaxBits);
    }

    void set(std::uint32_t i) noexcept {
        l0_[i >> 6] |= bit(i);
        l1_[i >> 12] |= bit(i >> 6);
        l2_ |= bit(i >> 12);
    }

    void clear(std::uint32_t i) noexcept {
        l0_[i >> 6] &= ~bit(i);
        if (l0_[i >> 6] != 0) return;
        l1_[i >> 12] &= ~bit(i >> 6);
        if (l1_[i >> 12] != 0) return;
        l2_ &= ~bit(i >> 12);
    }

    [[nodiscard]] bool test(std::uint32_t i) const noexcept { return (l0_[i >> 6] & bit(i)) != 0; }
    [[nodiscard]] bool empty() const noexcept { return l2_ == 0; }

    [[nodiscard]] std::int32_t highest() const noexcept {
        return l2_ == 0 ? kNone : descend(top(l2_));
    }

    // Highest set position strictly below i.
    [[nodiscard]] std::int32_t below(std::uint32_t i) const noexcept {
        if (const auto w = l0_[i >> 6] & (bit(i) - 1); w != 0) {
            return static_cast<std::int32_t>((i & ~63U) | top(w));
        }
        const std::uint32_t j = i >> 6;
        if (const auto w = l1_[j >> 6] & (bit(j) - 1); w != 0) {
            const std::uint32_t word = (j & ~63U) | top(w);
            return static_cast<std::int32_t>(word << 6 | top(l0_[word]));
        }
        const std::uint32_t k = j >> 6;
        if (const auto w = l2_ & (bit(k) - 1); w != 0) return descend(top(w));
        return kNone;
    }

  private:
    static std::uint64_t bit(std::uint32_t i) noexcept { return std::uint64_t{1} << (i & 63); }
    static std::uint32_t top(std::uint64_t w) noexcept {
        return 63U - static_cast<std::uint32_t>(std::countl_zero(w));
    }
    [[nodiscard]] std::int32_t descend(std::uint32_t k) const noexcept {
        const std::uint32_t j = k << 6 | top(l1_[k]);
        return static_cast<std::int32_t>(j << 6 | top(l0_[j]));
    }

    std::vector<std::uint64_t> l0_;
    std::vector<std::uint64_t> l1_;
    std::uint64_t l2_{0};
};

}  // namespace titan
