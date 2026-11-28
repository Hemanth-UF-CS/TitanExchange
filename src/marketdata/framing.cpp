#include "titan/marketdata/itch/framing.hpp"

#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

#include "titan/core/endian.hpp"

namespace titan::itch {

FrameReader::FrameReader(int fd, std::size_t buffer)
    : fd_(fd),
      cap_(std::max(buffer, kMinBuffer)),
      buf_(std::make_unique_for_overwrite<std::byte[]>(cap_)) {}

bool FrameReader::ensure(std::size_t need) {
    while (end_ - pos_ < need) {
        if (eof_ || error_) return false;
        if (cap_ - pos_ < need) {
            std::memmove(buf_.get(), buf_.get() + pos_, end_ - pos_);
            end_ -= pos_;
            pos_ = 0;
        }
        const ssize_t n = ::read(fd_, buf_.get() + end_, cap_ - end_);
        if (n > 0) {
            end_ += static_cast<std::size_t>(n);
        } else if (n == 0) {
            eof_ = true;
        } else if (errno != EINTR) {
            error_ = true;
        }
    }
    return true;
}

FrameStatus FrameReader::next(std::span<const std::byte>& out) {
    if (!ensure(2)) {
        if (error_) return FrameStatus::IoError;
        return pos_ == end_ ? FrameStatus::End : FrameStatus::Truncated;
    }
    const std::size_t len = load_be<std::uint16_t>(buf_.get() + pos_);
    if (len == 0) {
        pos_ += 2;
        consumed_ += 2;
        return FrameStatus::EndOfSession;
    }
    if (!ensure(2 + len)) return error_ ? FrameStatus::IoError : FrameStatus::Truncated;
    out = {buf_.get() + pos_ + 2, len};
    pos_ += 2 + len;
    consumed_ += 2 + len;
    return FrameStatus::Message;
}

FrameStatus FrameView::next(std::span<const std::byte>& out) noexcept {
    if (data_.empty()) return FrameStatus::End;
    if (data_.size() < 2) return FrameStatus::Truncated;
    const std::size_t len = load_be<std::uint16_t>(data_.data());
    if (len == 0) {
        data_ = data_.subspan(2);
        return FrameStatus::EndOfSession;
    }
    if (data_.size() - 2 < len) return FrameStatus::Truncated;
    out = data_.subspan(2, len);
    data_ = data_.subspan(2 + len);
    return FrameStatus::Message;
}

}  // namespace titan::itch
