#include "titan/networking/socket.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <system_error>

namespace titan::net {

namespace {

[[noreturn]] void fail(const char* what) {
    throw std::system_error(errno, std::generic_category(), what);
}

sockaddr_in loopback(std::uint16_t port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return a;
}

const sockaddr* generic(const sockaddr_in& a) {
    return reinterpret_cast<const sockaddr*>(&a);
}

Fd make_socket(int type) {
    Fd fd(::socket(AF_INET, type, 0));
    if (!fd) fail("socket");
    if (::fcntl(fd.get(), F_SETFD, FD_CLOEXEC) < 0) fail("fcntl");
#ifdef SO_NOSIGPIPE
    const int on = 1;
    ::setsockopt(fd.get(), SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    return fd;
}

#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

}  // namespace

void Fd::reset() noexcept {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
}

Fd tcp_listen(std::uint16_t port) {
    Fd fd = make_socket(SOCK_STREAM);
    const int on = 1;
    ::setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    const sockaddr_in a = loopback(port);
    if (::bind(fd.get(), generic(a), sizeof a) < 0) fail("bind");
    if (::listen(fd.get(), 64) < 0) fail("listen");
    set_nonblocking(fd.get());
    return fd;
}

Fd tcp_connect(std::uint16_t port) {
    Fd fd = make_socket(SOCK_STREAM);
    const sockaddr_in a = loopback(port);
    if (::connect(fd.get(), generic(a), sizeof a) < 0) fail("connect");
    set_nodelay(fd.get());
    return fd;
}

Fd udp_bind(std::uint16_t port, int rcvbuf) {
    Fd fd = make_socket(SOCK_DGRAM);
    ::setsockopt(fd.get(), SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof rcvbuf);
    const sockaddr_in a = loopback(port);
    if (::bind(fd.get(), generic(a), sizeof a) < 0) fail("bind");
    return fd;
}

Fd udp_connect(std::uint16_t port) {
    Fd fd = make_socket(SOCK_DGRAM);
    const sockaddr_in a = loopback(port);
    if (::connect(fd.get(), generic(a), sizeof a) < 0) fail("connect");
    set_nonblocking(fd.get());
    return fd;
}

std::uint16_t local_port(const Fd& fd) {
    sockaddr_in a{};
    socklen_t len = sizeof a;
    if (::getsockname(fd.get(), reinterpret_cast<sockaddr*>(&a), &len) < 0) fail("getsockname");
    return ntohs(a.sin_port);
}

Fd accept_nonblocking(const Fd& listener) {
    Fd fd(::accept(listener.get(), nullptr, nullptr));
    if (!fd) return fd;
    ::fcntl(fd.get(), F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    const int on = 1;
    ::setsockopt(fd.get(), SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    set_nonblocking(fd.get());
    set_nodelay(fd.get());
    return fd;
}

void set_nonblocking(int fd) {
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) fail("fcntl");
}

void set_nodelay(int fd) {
    const int on = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
}

IoResult read_some(int fd, std::span<std::byte> buf) noexcept {
    for (;;) {
        const ssize_t n = ::recv(fd, buf.data(), buf.size(), 0);
        if (n > 0) return {IoStatus::Ok, static_cast<std::size_t>(n)};
        if (n == 0) return {IoStatus::Closed, 0};
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return {IoStatus::WouldBlock, 0};
        return {IoStatus::Error, 0};
    }
}

IoResult write_some(int fd, std::span<const std::byte> buf) noexcept {
    for (;;) {
        const ssize_t n = ::send(fd, buf.data(), buf.size(), kSendFlags);
        if (n >= 0) return {IoStatus::Ok, static_cast<std::size_t>(n)};
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS) {
            return {IoStatus::WouldBlock, 0};
        }
        return {IoStatus::Error, 0};
    }
}

bool read_exact(int fd, std::span<std::byte> buf) noexcept {
    while (!buf.empty()) {
        const IoResult r = read_some(fd, buf);
        if (r.status == IoStatus::WouldBlock) {
            pollfd p{fd, POLLIN, 0};
            ::poll(&p, 1, 1000);
            continue;
        }
        if (r.status != IoStatus::Ok) return false;
        buf = buf.subspan(r.bytes);
    }
    return true;
}

bool write_all(int fd, std::span<const std::byte> buf) noexcept {
    while (!buf.empty()) {
        const IoResult r = write_some(fd, buf);
        if (r.status == IoStatus::WouldBlock) {
            pollfd p{fd, POLLOUT, 0};
            ::poll(&p, 1, 1000);
            continue;
        }
        if (r.status != IoStatus::Ok) return false;
        buf = buf.subspan(r.bytes);
    }
    return true;
}

}  // namespace titan::net
