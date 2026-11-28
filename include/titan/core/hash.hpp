#pragma once

#include <concepts>
#include <cstdint>
#include <type_traits>

namespace titan {

// Order-sensitive 64-bit state hash. Values are fed as integers, never as raw struct bytes, so
// padding and endianness do not leak in and the digest is the same on every platform.
class StateHash {
  public:
    template <class T>
        requires(std::integral<T> || std::is_enum_v<T>)
    void add(T value) noexcept {
        std::uint64_t x;
        if constexpr (std::is_enum_v<T>) {
            x = static_cast<std::uint64_t>(static_cast<std::underlying_type_t<T>>(value));
        } else {
            x = static_cast<std::uint64_t>(value);
        }
        // splitmix64 finalizer over the running state
        h_ = (h_ ^ x) + 0x9e3779b97f4a7c15ULL;
        h_ = (h_ ^ (h_ >> 30)) * 0xbf58476d1ce4e5b9ULL;
        h_ = (h_ ^ (h_ >> 27)) * 0x94d049bb133111ebULL;
        h_ ^= h_ >> 31;
    }
    [[nodiscard]] std::uint64_t value() const noexcept { return h_; }

  private:
    std::uint64_t h_{0x7a1c9d3b5e2f4860ULL};
};

}  // namespace titan
