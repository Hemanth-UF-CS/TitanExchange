#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <system_error>

#include "titan/networking/poller.hpp"

namespace titan::net {

namespace {
void control(int ep, int op, int fd, std::uint64_t tag, bool read, bool write) {
    epoll_event ev{};
    ev.events = (read ? EPOLLIN : 0U) | (write ? EPOLLOUT : 0U);
    ev.data.u64 = tag;
    if (::epoll_ctl(ep, op, fd, &ev) < 0) {
        throw std::system_error(errno, std::generic_category(), "epoll_ctl");
    }
}
}  // namespace

Poller::Poller()
    : fd_(::epoll_create1(EPOLL_CLOEXEC)), wake_(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)) {
    if (!fd_ || !wake_) throw std::system_error(errno, std::generic_category(), "epoll");
    control(fd_.get(), EPOLL_CTL_ADD, wake_.get(), kWakeTag, true, false);
}

void Poller::add(int fd, std::uint64_t tag, bool read, bool write) {
    control(fd_.get(), EPOLL_CTL_ADD, fd, tag, read, write);
}

void Poller::update(int fd, std::uint64_t tag, bool read, bool write) {
    control(fd_.get(), EPOLL_CTL_MOD, fd, tag, read, write);
}

void Poller::remove(int fd) noexcept {
    ::epoll_ctl(fd_.get(), EPOLL_CTL_DEL, fd, nullptr);
}

std::size_t Poller::wait(std::span<PollEvent> out, int timeout_ms) {
    std::array<epoll_event, 64> evs;
    const int max = static_cast<int>(std::min(evs.size(), out.size()));
    const int n = ::epoll_wait(fd_.get(), evs.data(), max, timeout_ms);
    std::size_t k = 0;
    for (int i = 0; i < n; ++i) {
        const epoll_event& e = evs[static_cast<std::size_t>(i)];
        if (e.data.u64 == kWakeTag) {
            std::uint64_t drained;
            while (::read(wake_.get(), &drained, sizeof drained) > 0) {
            }
            continue;
        }
        out[k++] = {e.data.u64, (e.events & (EPOLLIN | EPOLLHUP | EPOLLERR)) != 0,
                    (e.events & EPOLLOUT) != 0};
    }
    return k;
}

void Poller::wake() noexcept {
    const std::uint64_t one = 1;
    [[maybe_unused]] const ssize_t n = ::write(wake_.get(), &one, sizeof one);
}

}  // namespace titan::net
