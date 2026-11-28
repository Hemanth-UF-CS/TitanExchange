#pragma once

#include <atomic>
#include <cstdint>

#include "titan/core/platform.hpp"

namespace titan {

// Lets a queue consumer sleep when idle without a lock on the producer's path.
//
// The consumer announces that it is about to sleep, then rechecks the queue; the producer publishes
// and then checks for a sleeper. Each side stores one variable and loads the other, so both need a
// seq_cst fence in between: with anything weaker each could miss the other's store and the wakeup
// would be lost.
class Doorbell {
  public:
    // Producer, after publishing. True if a wakeup should be delivered (at most once per sleep).
    [[nodiscard]] bool must_ring() noexcept {
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (TITAN_LIKELY(sleeping_.load(std::memory_order_relaxed) == 0)) return false;
        return sleeping_.exchange(0, std::memory_order_acq_rel) != 0;
    }
    void ring() noexcept {
        if (must_ring()) sleeping_.notify_one();
    }

    // Consumer. Call, then recheck the queue, then either sleep or disarm.
    void arm() noexcept {
        sleeping_.store(1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst);
    }
    void disarm() noexcept { sleeping_.store(0, std::memory_order_relaxed); }
    // Returns once rung. Only for consumers that block on the doorbell itself.
    void sleep() noexcept { sleeping_.wait(1, std::memory_order_acquire); }

  private:
    alignas(kCacheLine) std::atomic<std::uint32_t> sleeping_{0};
};

}  // namespace titan
