#pragma once

#include <cstdint>

namespace titan {

// xoshiro256** seeded with splitmix64. The std distributions are implementation defined, which
// would make "seed 42" mean different workloads on libc++ and libstdc++.
class Rng {
  public:
    explicit Rng(std::uint64_t seed) noexcept {
        for (auto& w : s_) {
            seed += 0x9e3779b97f4a7c15ULL;
            std::uint64_t z = seed;
            z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
            z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
            w = z ^ (z >> 31);
        }
    }

    std::uint64_t next() noexcept {
        const std::uint64_t result = rotl(s_[1] * 5, 7) * 9;
        const std::uint64_t t = s_[1] << 17;
        s_[2] ^= s_[0];
        s_[3] ^= s_[1];
        s_[1] ^= s_[2];
        s_[0] ^= s_[3];
        s_[2] ^= t;
        s_[3] = rotl(s_[3], 45);
        return result;
    }

    // Uniform in [0, n). Bias is below 2^-32 for the 32-bit ranges used here.
    std::uint32_t below(std::uint32_t n) noexcept {
        return static_cast<std::uint32_t>(((next() >> 32) * n) >> 32);
    }
    std::int64_t range(std::int64_t lo, std::int64_t hi) noexcept {
        return lo + static_cast<std::int64_t>(below(static_cast<std::uint32_t>(hi - lo + 1)));
    }
    bool chance(std::uint32_t percent) noexcept { return below(100) < percent; }

    // Number of failures before success, geometric with p = 1/2^k. Used for price offsets.
    std::uint32_t geometric(std::uint32_t k, std::uint32_t cap) noexcept {
        std::uint32_t n = 0;
        while (n < cap && (next() >> (64 - k)) != 0) ++n;
        return n;
    }

  private:
    static constexpr std::uint64_t rotl(std::uint64_t x, int k) noexcept {
        return (x << k) | (x >> (64 - k));
    }
    std::uint64_t s_[4];
};

}  // namespace titan
