#pragma once

#include <atomic>
#include <bit>
#include <memory>
#include <mutex>

#include "titan/core/platform.hpp"

namespace titan {

// Baselines for the queue benchmark. Same interface and capacity semantics as SpscRing.

template <class T>
class MutexQueue {
  public:
    explicit MutexQueue(std::size_t capacity)
        : mask_(std::bit_ceil(capacity) - 1), slots_(std::make_unique<T[]>(mask_ + 1)) {}
    bool try_push(const T& v) {
        const std::lock_guard lock(m_);
        if (tail_ - head_ > mask_) return false;
        slots_[tail_++ & mask_] = v;
        return true;
    }
    bool try_pop(T& out) {
        const std::lock_guard lock(m_);
        if (head_ == tail_) return false;
        out = slots_[head_++ & mask_];
        return true;
    }

  private:
    std::mutex m_;
    std::size_t mask_;
    std::unique_ptr<T[]> slots_;
    std::size_t head_{0};
    std::size_t tail_{0};
};

// Correct but naive: sequentially consistent everywhere, both counters on one line, and the
// opposite counter is read on every call.
template <class T>
class NaiveSpsc {
  public:
    explicit NaiveSpsc(std::size_t capacity)
        : mask_(std::bit_ceil(capacity) - 1), slots_(std::make_unique<T[]>(mask_ + 1)) {}
    bool try_push(const T& v) noexcept {
        if (tail_.load() - head_.load() > mask_) return false;
        slots_[tail_.load() & mask_] = v;
        tail_.fetch_add(1);
        return true;
    }
    bool try_pop(T& out) noexcept {
        if (head_.load() == tail_.load()) return false;
        out = slots_[head_.load() & mask_];
        head_.fetch_add(1);
        return true;
    }

  private:
    std::size_t mask_;
    std::unique_ptr<T[]> slots_;
    std::atomic<std::size_t> head_{0};
    std::atomic<std::size_t> tail_{0};
};

// Acquire/release and padded counters, but no cached copy of the opposite index. Isolates how much
// of the gain comes from each step.
template <class T>
class PaddedSpsc {
  public:
    explicit PaddedSpsc(std::size_t capacity)
        : mask_(std::bit_ceil(capacity) - 1), slots_(std::make_unique<T[]>(mask_ + 1)) {}
    bool try_push(const T& v) noexcept {
        const std::size_t t = tail_.load(std::memory_order_relaxed);
        if (t - head_.load(std::memory_order_acquire) > mask_) return false;
        slots_[t & mask_] = v;
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }
    bool try_pop(T& out) noexcept {
        const std::size_t h = head_.load(std::memory_order_relaxed);
        if (h == tail_.load(std::memory_order_acquire)) return false;
        out = slots_[h & mask_];
        head_.store(h + 1, std::memory_order_release);
        return true;
    }

  private:
    std::size_t mask_;
    std::unique_ptr<T[]> slots_;
    alignas(kCacheLine) std::atomic<std::size_t> head_{0};
    alignas(kCacheLine) std::atomic<std::size_t> tail_{0};
};

}  // namespace titan
