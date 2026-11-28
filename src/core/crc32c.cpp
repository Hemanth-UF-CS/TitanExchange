#include "titan/core/crc32c.hpp"

#include <array>

#include "titan/core/endian.hpp"

#if defined(__ARM_FEATURE_CRC32)
#include <arm_acle.h>
#elif defined(__SSE4_2__)
#include <nmmintrin.h>
#endif

namespace titan {

namespace {

constexpr std::array<std::uint32_t, 256> make_table() {
    std::array<std::uint32_t, 256> t{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1U) != 0 ? 0x82f63b78U ^ (c >> 1) : c >> 1;
        t[i] = c;
    }
    return t;
}
constexpr auto kTable = make_table();

}  // namespace

std::uint32_t crc32c_software(std::span<const std::byte> data, std::uint32_t seed) noexcept {
    std::uint32_t c = ~seed;
    for (const std::byte b : data)
        c = kTable[(c ^ std::to_integer<std::uint32_t>(b)) & 0xff] ^ (c >> 8);
    return ~c;
}

#if defined(__ARM_FEATURE_CRC32) || defined(__SSE4_2__)

bool crc32c_is_hardware() noexcept {
    return true;
}

std::uint32_t crc32c(std::span<const std::byte> data, std::uint32_t seed) noexcept {
    std::uint32_t c = ~seed;
    const std::byte* p = data.data();
    std::size_t n = data.size();
    for (; n >= 8; p += 8, n -= 8) {
        const auto w = load_le<std::uint64_t>(p);
#if defined(__ARM_FEATURE_CRC32)
        c = __crc32cd(c, w);
#else
        c = static_cast<std::uint32_t>(_mm_crc32_u64(c, w));
#endif
    }
    for (; n > 0; ++p, --n) {
        const auto b = std::to_integer<std::uint8_t>(*p);
#if defined(__ARM_FEATURE_CRC32)
        c = __crc32cb(c, b);
#else
        c = _mm_crc32_u8(c, b);
#endif
    }
    return ~c;
}

#else

bool crc32c_is_hardware() noexcept {
    return false;
}
std::uint32_t crc32c(std::span<const std::byte> data, std::uint32_t seed) noexcept {
    return crc32c_software(data, seed);
}

#endif

}  // namespace titan
