#pragma once

#include <cstdint>
#include <span>

#include "titan/networking/socket.hpp"

namespace titan::net {

struct PollEvent {
    std::uint64_t tag;
    bool readable;
    bool writable;
};

// Level-triggered readiness: kqueue on macOS, epoll on Linux. One thread waits, any thread may
// call wake().
class Poller {
  public:
    static constexpr std::uint64_t kWakeTag = ~0ULL;

    Poller();
    void add(int fd, std::uint64_t tag, bool read, bool write);
    void update(int fd, std::uint64_t tag, bool read, bool write);
    void remove(int fd) noexcept;
    // Returns the number of events written. Wakeups are consumed internally and not reported.
    std::size_t wait(std::span<PollEvent> out, int timeout_ms);
    void wake() noexcept;

  private:
    Fd fd_;
    Fd wake_;  // eventfd on Linux, unused on macOS (EVFILT_USER)
};

}  // namespace titan::net
