#include "alloc_hook.hpp"

#include <cstdlib>
#include <new>

#ifdef TITAN_NO_ALLOC_HOOK

namespace titan::test {
std::uint64_t allocations() noexcept {
    return 0;
}
}  // namespace titan::test

#else

namespace {
thread_local std::uint64_t g_count = 0;

void* counted(std::size_t n) {
    ++g_count;
    if (void* p = std::malloc(n != 0 ? n : 1)) return p;
    throw std::bad_alloc();
}
void* counted(std::size_t n, std::align_val_t a) {
    ++g_count;
    const auto align = static_cast<std::size_t>(a);
    if (void* p = std::aligned_alloc(align, (n + align - 1) / align * align)) return p;
    throw std::bad_alloc();
}
}  // namespace

namespace titan::test {
std::uint64_t allocations() noexcept {
    return g_count;
}
}  // namespace titan::test

void* operator new(std::size_t n) {
    return counted(n);
}
void* operator new[](std::size_t n) {
    return counted(n);
}
void* operator new(std::size_t n, std::align_val_t a) {
    return counted(n, a);
}
void* operator new[](std::size_t n, std::align_val_t a) {
    return counted(n, a);
}
void operator delete(void* p) noexcept {
    std::free(p);
}
void operator delete[](void* p) noexcept {
    std::free(p);
}
void operator delete(void* p, std::size_t) noexcept {
    std::free(p);
}
void operator delete[](void* p, std::size_t) noexcept {
    std::free(p);
}
void operator delete(void* p, std::align_val_t) noexcept {
    std::free(p);
}
void operator delete[](void* p, std::align_val_t) noexcept {
    std::free(p);
}
void operator delete(void* p, std::size_t, std::align_val_t) noexcept {
    std::free(p);
}
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept {
    std::free(p);
}

#endif
