// Negative control. Same ring with the release store weakened to relaxed. Under ThreadSanitizer
// this must be reported; if it is not, a clean TSan run of the real ring proves nothing.
#include <atomic>
#include <cstdio>
#include <thread>

namespace {
constexpr unsigned kMask = 63;
int slots[kMask + 1];
std::atomic<unsigned> head{0};
std::atomic<unsigned> tail{0};
}  // namespace

int main() {
    std::thread producer([] {
        for (unsigned i = 0; i < 100'000; ++i) {
            while (tail.load(std::memory_order_relaxed) - head.load(std::memory_order_acquire) >
                   kMask) {
                std::this_thread::yield();
            }
            slots[i & kMask] = static_cast<int>(i);
            tail.store(i + 1, std::memory_order_relaxed);  // bug: should be release
        }
    });
    long long sum = 0;
    for (unsigned i = 0; i < 100'000; ++i) {
        while (tail.load(std::memory_order_acquire) == i) std::this_thread::yield();
        sum += slots[i & kMask];
        head.store(i + 1, std::memory_order_release);
    }
    producer.join();
    std::printf("%lld\n", sum);
    return 0;
}
