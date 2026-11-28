#pragma once

#include <algorithm>
#include <atomic>
#include <bit>
#include <cassert>
#include <cstddef>
#include <memory>
#include <span>
#include <type_traits>

#include "titan/core/platform.hpp"

namespace titan {

// Bounded single-producer single-consumer queue.
//
// Wait-free for both sides: every call finishes in a bounded number of steps whatever the other
// thread does. A full queue is reported, never waited on or overwritten; what to do about it is
// the caller's decision. See docs/memory-ordering.md for the correctness argument.
//
// head_ and tail_ are free-running counters, so full and empty are distinguishable and all
// `capacity` slots are usable. Each side keeps a private copy of the other side's counter and
// rereads the shared one only when the copy says it cannot proceed, which is what keeps the two
// cache lines from bouncing on every operation.
template <class T>
    requires std::is_trivially_copyable_v<T>
class SpscRing {
  public:
    // Rounded up to a power of two.
    explicit SpscRing(std::size_t capacity)
        : mask_(std::bit_ceil(std::max<std::size_t>(capacity, 2)) - 1),
          slots_(std::make_unique<T[]>(mask_ + 1)) {}
    SpscRing(const SpscRing&) = delete;
    SpscRing& operator=(const SpscRing&) = delete;

    // Producer side.
    [[nodiscard]] bool try_push(const T& v) noexcept {
        const std::size_t t = prod_.tail.load(std::memory_order_relaxed);
        if (t - prod_.head_cache > mask_) {
            prod_.head_cache = cons_.head.load(std::memory_order_acquire);
            if (t - prod_.head_cache > mask_) return false;
        }
        slots_[t & mask_] = v;
        prod_.tail.store(t + 1, std::memory_order_release);
        return true;
    }

    // Pushes as many as fit with a single publication. Returns the number taken.
    [[nodiscard]] std::size_t push_batch(std::span<const T> in) noexcept {
        const std::size_t t = prod_.tail.load(std::memory_order_relaxed);
        std::size_t room = capacity() - (t - prod_.head_cache);
        if (room < in.size()) {
            prod_.head_cache = cons_.head.load(std::memory_order_acquire);
            room = capacity() - (t - prod_.head_cache);
        }
        const std::size_t n = std::min(room, in.size());
        for (std::size_t i = 0; i < n; ++i) slots_[(t + i) & mask_] = in[i];
        if (n != 0) prod_.tail.store(t + n, std::memory_order_release);
        return n;
    }

    // Consumer side.
    [[nodiscard]] bool try_pop(T& out) noexcept {
        const std::size_t h = cons_.head.load(std::memory_order_relaxed);
        if (h == cons_.tail_cache) {
            cons_.tail_cache = prod_.tail.load(std::memory_order_acquire);
            if (h == cons_.tail_cache) return false;
        }
        out = slots_[h & mask_];
        cons_.head.store(h + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] std::size_t pop_batch(std::span<T> out) noexcept {
        const std::size_t h = cons_.head.load(std::memory_order_relaxed);
        std::size_t ready = cons_.tail_cache - h;
        if (ready < out.size()) {
            cons_.tail_cache = prod_.tail.load(std::memory_order_acquire);
            ready = cons_.tail_cache - h;
        }
        const std::size_t n = std::min(ready, out.size());
        for (std::size_t i = 0; i < n; ++i) out[i] = slots_[(h + i) & mask_];
        if (n != 0) cons_.head.store(h + n, std::memory_order_release);
        return n;
    }

    [[nodiscard]] std::size_t capacity() const noexcept { return mask_ + 1; }
    // Racy by nature; a snapshot for monitoring only.
    [[nodiscard]] std::size_t size_approx() const noexcept {
        const std::size_t h = cons_.head.load(std::memory_order_acquire);
        const std::size_t t = prod_.tail.load(std::memory_order_acquire);
        return t - h;
    }

  private:
    struct alignas(kCacheLine) Producer {
        std::atomic<std::size_t> tail{0};
        std::size_t head_cache{0};
    };
    struct alignas(kCacheLine) Consumer {
        std::atomic<std::size_t> head{0};
        std::size_t tail_cache{0};
    };

    // Read-only after construction, so sharing a line with each other is harmless. alignas on the
    // structs below keeps them off the line the counters live on.
    const std::size_t mask_;
    const std::unique_ptr<T[]> slots_;
    Producer prod_;
    Consumer cons_;
};

static_assert(std::atomic<std::size_t>::is_always_lock_free);

}  // namespace titan
