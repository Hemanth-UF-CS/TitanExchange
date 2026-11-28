#pragma once

#include <cstdint>

namespace titan::test {

// Number of global operator new calls made by this thread. Linking alloc_hook.cpp replaces the
// global allocation functions for the whole binary.
std::uint64_t allocations() noexcept;

// ThreadSanitizer brings its own operator new, which cannot be replaced; counts are zero there.
#if defined(__SANITIZE_THREAD__)
#define TITAN_NO_ALLOC_HOOK 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define TITAN_NO_ALLOC_HOOK 1
#endif
#endif
#ifdef TITAN_NO_ALLOC_HOOK
inline constexpr bool kCountsAllocations = false;
#else
inline constexpr bool kCountsAllocations = true;
#endif

}  // namespace titan::test
