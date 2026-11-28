#pragma once

#include <bit>
#include <cassert>
#include <cstdint>
#include <memory>

#include "titan/core/types.hpp"
#include "titan/orderbook/order_pool.hpp"

namespace titan {

// Both mappings take the top bits of a 64-bit product or the low bits of the key. See
// docs/performance-analysis.md for why the choice matters.
struct IdentityHash {
    static std::uint64_t bucket(std::uint64_t key, std::uint32_t log2) noexcept {
        return key & ((std::uint64_t{1} << log2) - 1);
    }
};
struct FibonacciHash {
    static std::uint64_t bucket(std::uint64_t key, std::uint32_t log2) noexcept {
        return (key * 0x9e3779b97f4a7c15ULL) >> (64 - log2);
    }
};

// Runs of 8 consecutive ids share one 128-byte stretch of table, the runs themselves are scattered.
// Order ids are handed out in increasing order, so neighbours in id are neighbours in time.
struct BlockHash {
    static std::uint64_t bucket(std::uint64_t key, std::uint32_t log2) noexcept {
        return (((key >> 3) * 0x9e3779b97f4a7c15ULL) >> (67 - log2)) << 3 | (key & 7);
    }
};

// Consecutive ids go to alternate slots. A new id therefore usually lands on a cache line that is
// already hot, yet a solid block of live ids never forms a probe run longer than one, which is
// what makes plain identity hashing collapse under backward-shift deletion. The part of the key
// above the table size is scrambled into an offset so that strided keys still spread out.
struct SpacedHash {
    static std::uint64_t bucket(std::uint64_t key, std::uint32_t log2) noexcept {
        const std::uint64_t epoch = ((key >> (log2 - 1)) * 0x9e3779b97f4a7c15ULL) >> (64 - log2);
        return (key * 2 + epoch) & ((std::uint64_t{1} << log2) - 1);
    }
};

// Order id -> pool slot. Open addressing, linear probing, backward-shift deletion (no tombstones,
// so lookups do not decay over a long session). Sized for at most 50% load at `max_orders`;
// callers never insert more than that because every entry owns a pool slot.
template <class Hash>
class BasicOrderIndex {
  public:
    explicit BasicOrderIndex(std::uint32_t max_orders)
        : log2_(static_cast<std::uint32_t>(
              std::bit_width(std::bit_ceil(std::uint64_t{max_orders} * 2 + 16) - 1))),
          mask_((std::uint64_t{1} << log2_) - 1),
          table_(std::make_unique<Entry[]>(mask_ + 1)) {
        assert(log2_ >= 4);
    }

    [[nodiscard]] Slot find(OrderId id) const noexcept {
        std::uint64_t i = home(raw(id));
        for (;;) {
            const Entry& e = table_[i];
            if (e.slot == kNil) return kNil;
            if (e.key == raw(id)) return e.slot;
            i = (i + 1) & mask_;
        }
    }

    // Returns false if the id is already present.
    bool insert(OrderId id, Slot slot) noexcept {
        assert(size_ <= mask_ / 2);
        std::uint64_t i = home(raw(id));
        while (table_[i].slot != kNil) {
            if (table_[i].key == raw(id)) return false;
            i = (i + 1) & mask_;
        }
        table_[i] = {raw(id), slot};
        ++size_;
        return true;
    }

    bool erase(OrderId id) noexcept {
        std::uint64_t i = home(raw(id));
        while (table_[i].slot == kNil || table_[i].key != raw(id)) {
            if (table_[i].slot == kNil) return false;
            i = (i + 1) & mask_;
        }
        // Pull later members of the probe run back over the hole, skipping any entry whose home
        // lies cyclically in (hole, entry].
        std::uint64_t hole = i;
        for (std::uint64_t j = (hole + 1) & mask_; table_[j].slot != kNil; j = (j + 1) & mask_) {
            const std::uint64_t h = home(table_[j].key);
            if (((j - h) & mask_) >= ((j - hole) & mask_)) {
                table_[hole] = table_[j];
                hole = j;
            }
        }
        table_[hole].slot = kNil;
        --size_;
        return true;
    }

    [[nodiscard]] std::uint32_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t bytes() const noexcept { return (mask_ + 1) * sizeof(Entry); }

  private:
    struct Entry {
        std::uint64_t key{0};
        Slot slot{kNil};
    };
    [[nodiscard]] std::uint64_t home(std::uint64_t key) const noexcept {
        return Hash::bucket(key, log2_);
    }

    std::uint32_t log2_;
    std::uint64_t mask_;
    std::unique_ptr<Entry[]> table_;
    std::uint32_t size_{0};
};

#ifndef TITAN_INDEX_HASH
#define TITAN_INDEX_HASH SpacedHash
#endif
using OrderIndex = BasicOrderIndex<TITAN_INDEX_HASH>;

}  // namespace titan
