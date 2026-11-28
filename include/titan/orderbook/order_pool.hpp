#pragma once

#include <cassert>
#include <cstdint>
#include <memory>

#include "titan/core/types.hpp"

namespace titan {

using Slot = std::uint32_t;
inline constexpr Slot kNil = 0xffff'ffffU;

// One resting order plus its intrusive FIFO links. Exactly 32 bytes: two per 64-byte line, four
// per 128-byte line, and no node ever straddles a line.
struct alignas(32) OrderNode {
    OrderId id;
    Price price;
    Qty qty;
    Slot prev;
    Slot next;  // doubles as the free-list link while the node is unused
    ClientId client;
    SymbolId symbol;
    Side side;
    std::uint8_t live;
};
static_assert(sizeof(OrderNode) == 32);

// Fixed-capacity node store addressed by 32-bit slots. The free list is LIFO, so the node handed
// out next is the one most recently touched.
class OrderPool {
  public:
    explicit OrderPool(std::uint32_t capacity)
        : nodes_(std::make_unique<OrderNode[]>(capacity)), capacity_(capacity) {
        // Thread the list in ascending order so a fresh pool is handed out sequentially.
        for (std::uint32_t i = 0; i < capacity; ++i) {
            nodes_[i].next = i + 1 < capacity ? i + 1 : kNil;
            nodes_[i].live = 0;
        }
        free_ = capacity > 0 ? 0 : kNil;
    }

    // kNil when exhausted. Callers decide what that means.
    [[nodiscard]] Slot acquire() noexcept {
        const Slot s = free_;
        if (s == kNil) return kNil;
        free_ = nodes_[s].next;
        nodes_[s].live = 1;
        ++in_use_;
        return s;
    }

    void release(Slot s) noexcept {
        assert(s < capacity_ && nodes_[s].live);
        nodes_[s].live = 0;
        nodes_[s].next = free_;
        free_ = s;
        --in_use_;
    }

    OrderNode& operator[](Slot s) noexcept {
        assert(s < capacity_);
        return nodes_[s];
    }
    const OrderNode& operator[](Slot s) const noexcept {
        assert(s < capacity_);
        return nodes_[s];
    }

    [[nodiscard]] std::uint32_t in_use() const noexcept { return in_use_; }
    [[nodiscard]] std::uint32_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] std::size_t bytes() const noexcept { return sizeof(OrderNode) * capacity_; }

  private:
    std::unique_ptr<OrderNode[]> nodes_;
    std::uint32_t capacity_;
    std::uint32_t in_use_{0};
    Slot free_{kNil};
};

}  // namespace titan
