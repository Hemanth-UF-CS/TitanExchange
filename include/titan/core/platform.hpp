#pragma once

#include <cstddef>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace titan {

// Apple's performance cores use 128-byte lines. x86 has 64-byte lines but the adjacent-line
// prefetcher pulls pairs, so 128 would be defensible there too; we keep 64 and measure.
#if defined(__APPLE__) && defined(__aarch64__)
inline constexpr std::size_t kCacheLine = 128;
#else
inline constexpr std::size_t kCacheLine = 64;
#endif

inline void cpu_relax() noexcept {
#if defined(__aarch64__)
    // isb stalls long enough to be useful as a spin hint; `yield` is a nop on Apple cores.
    __asm__ __volatile__("isb" ::: "memory");
#elif defined(__x86_64__)
    _mm_pause();
#endif
}

#define TITAN_LIKELY(x) __builtin_expect(!!(x), 1)
#define TITAN_UNLIKELY(x) __builtin_expect(!!(x), 0)

}  // namespace titan
