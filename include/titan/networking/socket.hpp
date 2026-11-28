#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

namespace titan::net {

// Owning file descriptor.
class Fd {
  public:
    Fd() = default;
    explicit Fd(int fd) noexcept : fd_(fd) {}
    Fd(Fd&& o) noexcept : fd_(std::exchange(o.fd_, -1)) {}
    Fd& operator=(Fd&& o) noexcept {
        if (this != &o) {
            reset();
            fd_ = std::exchange(o.fd_, -1);
        }
        return *this;
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() { reset(); }
    void reset() noexcept;
    [[nodiscard]] int get() const noexcept { return fd_; }
    explicit operator bool() const noexcept { return fd_ >= 0; }

  private:
    int fd_{-1};
};

// All of these bind or connect to 127.0.0.1 and throw std::system_error on failure.
Fd tcp_listen(std::uint16_t port);
Fd tcp_connect(std::uint16_t port);
Fd udp_bind(std::uint16_t port, int rcvbuf = 1 << 20);
Fd udp_connect(std::uint16_t port);
std::uint16_t local_port(const Fd& fd);
// Invalid Fd when there is nothing to accept.
Fd accept_nonblocking(const Fd& listener);
void set_nonblocking(int fd);
void set_nodelay(int fd);

enum class IoStatus : std::uint8_t { Ok, WouldBlock, Closed, Error };
struct IoResult {
    IoStatus status;
    std::size_t bytes;
};
IoResult read_some(int fd, std::span<std::byte> buf) noexcept;
IoResult write_some(int fd, std::span<const std::byte> buf) noexcept;
// Blocking helpers for clients and tools; false on EOF or error.
bool read_exact(int fd, std::span<std::byte> buf) noexcept;
bool write_all(int fd, std::span<const std::byte> buf) noexcept;

}  // namespace titan::net
