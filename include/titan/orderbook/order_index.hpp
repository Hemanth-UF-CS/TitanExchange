#pragma once

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstdint>
#include <memory>
#include <utility>

#include "titan/core/platform.hpp"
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

// Order id -> pool slot. Open addressing, linear probing with Robin Hood ordering, backward-shift
// deletion (no tombstones, so lookups do not decay over a long session). Sized for at most 50% load
// at `max_orders`; callers never insert more than that because every entry owns a pool slot.
//
// Robin Hood keeps every probe run sorted by home position. That is what lets an erase stop at the
// first entry that sits in its home slot instead of scanning to the end of the run, which matters
// when a block of fresh ids lands next to a block of old ones.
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
        for (std::uint64_t dist = 0;; ++dist, i = (i + 1) & mask_) {
            const Entry& e = table_[i];
            if (e.slot == kNil) return kNil;
            if (e.key == raw(id)) return e.slot;
            // An entry closer to home than we are would have been displaced by our key.
            if (TITAN_UNLIKELY(dist > 0) && displacement(i) < dist) return kNil;
        }
    }

    // Returns false if the id is already present.
    bool insert(OrderId id, Slot slot) noexcept {
        assert(size_ <= mask_ / 2);
        Entry in{raw(id), slot};
        std::uint64_t i = home(in.key);
        bool placed = false;  // once true, `in` is an evicted entry and cannot be a duplicate
        for (std::uint64_t dist = 0; table_[i].slot != kNil; ++dist, i = (i + 1) & mask_) {
            if (!placed && table_[i].key == in.key) return false;
            if (const std::uint64_t theirs = displacement(i); theirs < dist) {
                std::swap(in, table_[i]);
                dist = theirs;
                placed = true;
            }
        }
        table_[i] = in;
        ++size_;
        return true;
    }

    bool erase(OrderId id) noexcept {
        std::uint64_t i = home(raw(id));
        for (std::uint64_t dist = 0;; ++dist, i = (i + 1) & mask_) {
            if (table_[i].slot == kNil) return false;
            if (table_[i].key == raw(id)) break;
            if (dist > 0 && displacement(i) < dist) return false;
        }
        std::uint64_t next = (i + 1) & mask_;
        while (table_[next].slot != kNil && displacement(next) != 0) {
            table_[i] = table_[next];
            i = next;
            next = (next + 1) & mask_;
        }
        table_[i].slot = kNil;
        --size_;
        return true;
    }

    // Robin Hood invariant: walking a run, displacement grows by at most one per step, so no entry
    // is further from home than the one in front of it allows. Empty slots end runs. For tests.
    [[nodiscard]] bool valid() const noexcept {
        std::uint32_t seen = 0;
        for (std::uint64_t i = 0; i <= mask_; ++i) {
            if (table_[i].slot == kNil) continue;
            ++seen;
            const std::uint64_t d = displacement(i);
            const std::uint64_t prev = (i - 1) & mask_;
            if (d > 0 && (table_[prev].slot == kNil || displacement(prev) + 1 < d)) return false;
        }
        return seen == size_;
    }

    // Longest distance of any entry from its home slot. O(table), for tests.
    [[nodiscard]] std::uint64_t max_displacement() const noexcept {
        std::uint64_t worst = 0;
        for (std::uint64_t i = 0; i <= mask_; ++i) {
            if (table_[i].slot != kNil) worst = std::max(worst, displacement(i));
        }
        return worst;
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
    [[nodiscard]] std::uint64_t displacement(std::uint64_t i) const noexcept {
        return (i - home(table_[i].key)) & mask_;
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
