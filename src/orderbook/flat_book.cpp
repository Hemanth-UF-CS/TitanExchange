#include "titan/orderbook/flat_book.hpp"

namespace titan {

void FlatBook::rest(const RestingOrder& o) {
    const Slot slot = st_->pool.acquire();
    assert(slot != kNil && "caller must reserve pool capacity");
    Level& level = ladder(o.side).find_or_create(o.price);

    OrderNode& n = st_->pool[slot];
    n.id = o.id;
    n.price = o.price;
    n.qty = o.qty;
    n.client = o.client;
    n.symbol = symbol_;
    n.side = o.side;
    n.prev = level.tail;
    n.next = kNil;

    if (level.tail != kNil) {
        st_->pool[level.tail].next = slot;
    } else {
        level.head = slot;
    }
    level.tail = slot;
    ++level.orders;
    level.qty += o.qty;

    st_->index.insert(o.id, slot);
    ++count_;
}

RestingOrder FlatBook::cancel_at(Handle slot) noexcept {
    OrderNode& n = st_->pool[slot];
    const RestingOrder o = view(n);

    PriceLadder& book = ladder(n.side);
    Level& level = *book.find(n.price);
    if (n.prev != kNil) {
        st_->pool[n.prev].next = n.next;
    } else {
        level.head = n.next;
    }
    if (n.next != kNil) {
        st_->pool[n.next].prev = n.prev;
    } else {
        level.tail = n.prev;
    }
    level.qty -= n.qty;
    if (--level.orders == 0) book.remove(n.price);

    st_->index.erase(o.id);
    st_->pool.release(slot);
    --count_;
    return o;
}

bool FlatBook::reduce_at(Handle slot, Qty qty) noexcept {
    OrderNode& n = st_->pool[slot];
    if (qty == 0 || qty > n.qty) return false;
    ladder(n.side).find(n.price)->qty -= n.qty - qty;
    n.qty = qty;
    return true;
}

std::optional<RestingOrder> FlatBook::cancel(OrderId id) noexcept {
    const Slot slot = lookup(id);
    if (slot == kNil) return std::nullopt;
    return cancel_at(slot);
}

bool FlatBook::reduce_to(OrderId id, Qty qty) noexcept {
    const Slot slot = lookup(id);
    return slot != kNil && reduce_at(slot, qty);
}

std::optional<RestingOrder> FlatBook::find(OrderId id) const noexcept {
    const Slot slot = lookup(id);
    if (slot == kNil) return std::nullopt;
    return view(st_->pool[slot]);
}

std::vector<LevelView> FlatBook::depth(Side s, std::size_t max_levels) const {
    std::vector<LevelView> out;
    if (max_levels == 0) return out;
    ladder(s).for_each([&](Price p, const Level& l) {
        out.push_back({p, l.qty, l.orders});
        return out.size() < max_levels;
    });
    return out;
}

// Without self-trade prevention the level totals are enough. With it we have to look at owners.
bool FlatBook::fok_can_fill(const IncomingOrder& in) const {
    QtySum available = 0;
    ladder(opposite(in.side)).for_each([&](Price p, const Level& level) {
        if (in.type == OrdType::Limit && !crosses(in.side, in.price, p)) return false;
        if (in.stp == StpPolicy::None) {
            available += level.qty;
            return available < in.qty;
        }
        for (Slot i = level.head; i != kNil; i = st_->pool[i].next) {
            const OrderNode& n = st_->pool[i];
            if (n.client == in.client) {
                if (in.stp != StpPolicy::CancelOldest) return false;
                continue;
            }
            available += n.qty;
            if (available >= in.qty) return false;
        }
        return true;
    });
    return available >= in.qty;
}

bool FlatBook::valid() const {
    if (!bids_.valid() || !asks_.valid()) return false;
    std::size_t total = 0;
    bool ok = true;
    for (const Side s : {Side::Buy, Side::Sell}) {
        ladder(s).for_each([&](Price p, const Level& level) {
            QtySum qty = 0;
            std::uint32_t n = 0;
            Slot prev = kNil;
            for (Slot i = level.head; i != kNil; i = st_->pool[i].next) {
                const OrderNode& o = st_->pool[i];
                ok = ok && o.live && o.qty > 0 && o.price == p && o.side == s && o.prev == prev &&
                     o.symbol == symbol_ && st_->index.find(o.id) == i;
                qty += o.qty;
                ++n;
                prev = i;
            }
            ok = ok && prev == level.tail && n == level.orders && qty == level.qty;
            total += n;
            return ok;
        });
    }
    return ok && total == count_;
}

}  // namespace titan
