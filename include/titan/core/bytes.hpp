#pragma once

#include <concepts>
#include <cstddef>
#include <span>
#include <vector>

#include "titan/core/endian.hpp"

namespace titan {

// Little-endian cursor pair for on-disk formats. The reader goes sticky-bad on underflow, so
// callers can decode a whole record and check once at the end.
class ByteWriter {
  public:
    explicit ByteWriter(std::vector<std::byte>& out) : out_(out) {}
    template <std::unsigned_integral T>
    void put(T v) {
        const std::size_t at = out_.size();
        out_.resize(at + sizeof v);
        store_le(out_.data() + at, v);
    }

  private:
    std::vector<std::byte>& out_;
};

class ByteReader {
  public:
    explicit ByteReader(std::span<const std::byte> in) : in_(in) {}
    template <std::unsigned_integral T>
    T get() {
        if (in_.size() - pos_ < sizeof(T)) {
            ok_ = false;
            return T{};
        }
        const T v = load_le<T>(in_.data() + pos_);
        pos_ += sizeof(T);
        return v;
    }
    [[nodiscard]] bool ok() const noexcept { return ok_; }
    [[nodiscard]] bool done() const noexcept { return ok_ && pos_ == in_.size(); }

  private:
    std::span<const std::byte> in_;
    std::size_t pos_{0};
    bool ok_{true};
};

}  // namespace titan
