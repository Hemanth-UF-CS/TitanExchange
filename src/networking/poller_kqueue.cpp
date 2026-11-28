#include <sys/event.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <system_error>

#include "titan/networking/poller.hpp"

namespace titan::net {

namespace {
void* as_udata(std::uint64_t tag) {
    return reinterpret_cast<void*>(tag);
}

void change(int kq, int fd, std::int16_t filter, bool on, std::uint64_t tag) {
    struct kevent ev;
    EV_SET(&ev, fd, filter, on ? EV_ADD | EV_ENABLE : EV_DELETE, 0, 0, as_udata(tag));
    if (::kevent(kq, &ev, 1, nullptr, 0, nullptr) < 0 && on) {
        throw std::system_error(errno, std::generic_category(), "kevent");
    }
}
}  // namespace

Poller::Poller() : fd_(::kqueue()) {
    if (!fd_) throw std::system_error(errno, std::generic_category(), "kqueue");
    struct kevent ev;
    EV_SET(&ev, 0, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, as_udata(kWakeTag));
    if (::kevent(fd_.get(), &ev, 1, nullptr, 0, nullptr) < 0) {
        throw std::system_error(errno, std::generic_category(), "kevent");
    }
}

void Poller::add(int fd, std::uint64_t tag, bool read, bool write) {
    if (read) change(fd_.get(), fd, EVFILT_READ, true, tag);
    if (write) change(fd_.get(), fd, EVFILT_WRITE, true, tag);
}

void Poller::update(int fd, std::uint64_t tag, bool read, bool write) {
    change(fd_.get(), fd, EVFILT_READ, read, tag);
    change(fd_.get(), fd, EVFILT_WRITE, write, tag);
}

void Poller::remove(int fd) noexcept {
    for (const std::int16_t f : {std::int16_t{EVFILT_READ}, std::int16_t{EVFILT_WRITE}}) {
        struct kevent ev;
        EV_SET(&ev, fd, f, EV_DELETE, 0, 0, nullptr);
        ::kevent(fd_.get(), &ev, 1, nullptr, 0, nullptr);
    }
}

std::size_t Poller::wait(std::span<PollEvent> out, int timeout_ms) {
    std::array<struct kevent, 64> evs;
    const timespec ts{timeout_ms / 1000, (timeout_ms % 1000) * 1'000'000L};
    const int max = static_cast<int>(std::min(evs.size(), out.size()));
    const int n = ::kevent(fd_.get(), nullptr, 0, evs.data(), max, timeout_ms < 0 ? nullptr : &ts);
    std::size_t k = 0;
    for (int i = 0; i < n; ++i) {
        const auto& e = evs[static_cast<std::size_t>(i)];
        const auto tag = reinterpret_cast<std::uint64_t>(e.udata);
        if (tag == kWakeTag) continue;
        out[k++] = {tag, e.filter == EVFILT_READ, e.filter == EVFILT_WRITE};
    }
    return k;
}

void Poller::wake() noexcept {
    struct kevent ev;
    EV_SET(&ev, 0, EVFILT_USER, 0, NOTE_TRIGGER, 0, as_udata(kWakeTag));
    ::kevent(fd_.get(), &ev, 1, nullptr, 0, nullptr);
}

}  // namespace titan::net
