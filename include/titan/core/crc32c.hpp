#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace titan {

// CRC-32C (Castagnoli). Uses the ARMv8 or SSE4.2 instruction when the target has it.
[[nodiscard]] std::uint32_t crc32c(std::span<const std::byte> data,
                                   std::uint32_t seed = 0) noexcept;
// Table version, always available. Exposed so tests can compare the two.
[[nodiscard]] std::uint32_t crc32c_software(std::span<const std::byte> data,
                                            std::uint32_t seed = 0) noexcept;
[[nodiscard]] bool crc32c_is_hardware() noexcept;

}  // namespace titan
