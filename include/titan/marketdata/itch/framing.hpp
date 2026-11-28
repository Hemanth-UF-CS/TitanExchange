#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace titan::itch {

enum class FrameStatus : std::uint8_t {
    Message,
    End,           // clean end of input
    EndOfSession,  // zero-length frame
    Truncated,     // input ended inside a frame
    IoError,
};

// Reads NASDAQ BinaryFILE framing (2-byte big-endian length, then payload) from a file descriptor
// through one fixed buffer. Memory use does not depend on file size, and a pipe works as well as
// a file, so `gunzip -c day.gz | itch_replay -` never touches the disk.
class FrameReader {
  public:
    static constexpr std::size_t kMinBuffer = 2 + 0xffff;

    explicit FrameReader(int fd, std::size_t buffer = 1U << 20);

    // `out` stays valid until the next call.
    FrameStatus next(std::span<const std::byte>& out);
    [[nodiscard]] std::uint64_t bytes() const noexcept { return consumed_; }

  private:
    // Ensures `need` contiguous bytes at pos_. False at end of input or on error.
    bool ensure(std::size_t need);

    int fd_;
    std::size_t cap_;
    std::unique_ptr<std::byte[]> buf_;
    std::size_t pos_{0};
    std::size_t end_{0};
    std::uint64_t consumed_{0};
    bool eof_{false};
    bool error_{false};
};

// Same framing over memory, for tests and fuzzing.
class FrameView {
  public:
    explicit FrameView(std::span<const std::byte> data) : data_(data) {}
    FrameStatus next(std::span<const std::byte>& out) noexcept;

  private:
    std::span<const std::byte> data_;
};

}  // namespace titan::itch
