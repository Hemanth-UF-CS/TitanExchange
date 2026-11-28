#pragma once

#include <cstdint>

namespace titan::test {

// Number of global operator new calls made by this thread. Linking alloc_hook.cpp replaces the
// global allocation functions for the whole binary.
std::uint64_t allocations() noexcept;

}  // namespace titan::test
