#include "titan/marketdata/itch/book_builder.hpp"

namespace titan::itch {

std::uint64_t FeedState::digest_extra(StateHash& h) const {
    h.add(broken_trades);
    h.add(static_cast<std::uint8_t>(system_event));
    h.add(anomalies.total());
    return h.value();
}

void BookBuilder::add(const Header& h, OrderRef ref, char side, std::uint32_t shares,
                      const Stock& stock, std::uint32_t price) {
    tick(h);
    Anomalies& a = feed_.anomalies;
    if (shares == 0) {
        ++a.zero_shares;
    } else if (price == 0) {
        ++a.zero_price;
    } else if (index_.find(OrderId{ref}) != kNil) {
        ++a.duplicate_ref;
    } else if (pool_.in_use() == pool_.capacity()) {
        ++a.capacity;
    } else {
        stats_[h.locate].stock = stock;
        insert(h.locate, ref, side == 'B' ? Side::Buy : Side::Sell, shares,
               Price{static_cast<std::int32_t>(price)});
    }
}

void BookBuilder::insert(std::uint16_t locate, OrderRef ref, Side side, Qty shares, Price price) {
    const Slot slot = pool_.acquire();
    Level& level = book(locate).side(side).find_or_create(price);
    OrderNode& n = pool_[slot];
    n.id = OrderId{ref};
    n.price = price;
    n.qty = shares;
    n.client = ClientId{0};
    n.symbol = SymbolId{locate};
    n.side = side;
    n.prev = level.tail;
    n.next = kNil;
    if (level.tail != kNil) {
        pool_[level.tail].next = slot;
    } else {
        level.head = slot;
    }
    level.tail = slot;
    ++level.orders;
    level.qty += shares;
    index_.insert(OrderId{ref}, slot);
    if (pool_.in_use() > peak_) peak_ = pool_.in_use();
}

Slot BookBuilder::owned(const Header& h, OrderRef ref) noexcept {
    const Slot s = index_.find(OrderId{ref});
    if (TITAN_UNLIKELY(s == kNil)) {
        ++feed_.anomalies.unknown_order;
        return kNil;
    }
    if (TITAN_UNLIKELY(raw(pool_[s].symbol) != h.locate)) {
        ++feed_.anomalies.locate_mismatch;
        return kNil;
    }
    return s;
}

bool BookBuilder::reduce(const Header& h, OrderRef ref, std::uint32_t shares) {
    tick(h);
    const Slot s = owned(h, ref);
    if (s == kNil) return false;
    OrderNode& n = pool_[s];
    if (shares == 0) {
        ++feed_.anomalies.zero_shares;
        return false;
    }
    if (shares > n.qty) {
        ++feed_.anomalies.over_reduction;
        return false;
    }
    reduced_price_ = static_cast<std::uint32_t>(n.price.v);
    if (shares == n.qty) {
        remove(s);
    } else {
        n.qty -= shares;
        books_[h.locate]->side(n.side).find(n.price)->qty -= shares;
    }
    return true;
}

void BookBuilder::remove(Slot s) noexcept {
    OrderNode& n = pool_[s];
    PriceLadder& ladder = books_[raw(n.symbol)]->side(n.side);
    Level& level = *ladder.find(n.price);
    if (n.prev != kNil) {
        pool_[n.prev].next = n.next;
    } else {
        level.head = n.next;
    }
    if (n.next != kNil) {
        pool_[n.next].prev = n.prev;
    } else {
        level.tail = n.prev;
    }
    level.qty -= n.qty;
    if (--level.orders == 0) ladder.remove(n.price);
    index_.erase(n.id);
    pool_.release(s);
}

void BookBuilder::on(const OrderReplace& m) {
    tick(m.h);
    const Slot s = owned(m.h, m.ref);
    if (s == kNil) return;
    Anomalies& a = feed_.anomalies;
    if (m.shares == 0) {
        ++a.zero_shares;
    } else if (m.price == 0) {
        ++a.zero_price;
    } else if (index_.find(OrderId{m.new_ref}) != kNil) {
        ++a.duplicate_ref;
    } else {
        const Side side = pool_[s].side;
        remove(s);
        insert(m.h.locate, m.new_ref, side, m.shares, Price{static_cast<std::int32_t>(m.price)});
    }
}

std::optional<LevelView> BookBuilder::best(std::uint16_t locate, Side s) const {
    const auto d = depth(locate, s, 1);
    if (d.empty()) return std::nullopt;
    return d.front();
}

std::vector<LevelView> BookBuilder::depth(std::uint16_t locate, Side s, std::size_t n) const {
    std::vector<LevelView> out;
    if (!books_[locate] || n == 0) return out;
    books_[locate]->side(s).for_each([&](Price p, const Level& l) {
        out.push_back({p, l.qty, l.orders});
        return out.size() < n;
    });
    return out;
}

std::size_t BookBuilder::bytes() const noexcept {
    std::size_t b = pool_.bytes() + index_.bytes() + stats_.size() * sizeof(InstrumentStats);
    for (const auto& p : books_) {
        if (p) b += sizeof(Pair) + p->bids.bytes() + p->asks.bytes();
    }
    return b;
}

std::uint64_t BookBuilder::rebases() const noexcept {
    std::uint64_t n = 0;
    for (const auto& p : books_) {
        if (p) n += p->bids.rebases() + p->asks.rebases();
    }
    return n;
}

std::size_t BookBuilder::crossed_books() const {
    std::size_t n = 0;
    for (const auto& p : books_) {
        n += p && !p->bids.empty() && !p->asks.empty() &&
             p->bids.best_price() >= p->asks.best_price();
    }
    return n;
}

std::uint64_t BookBuilder::digest() const {
    StateHash h;
    for (std::size_t loc = 0; loc < kLocates; ++loc) {
        const InstrumentStats& st = stats_[loc];
        if (!books_[loc] && st.stock[0] == ' ' && st.volume == 0 && st.cross_volume == 0) continue;
        h.add(loc);
        h.add(static_cast<std::uint8_t>(st.trading_state));
        h.add(st.executions);
        h.add(st.volume);
        h.add(st.cross_volume);
        h.add(st.last_price);
        if (!books_[loc]) continue;
        for (const Side s : {Side::Buy, Side::Sell}) {
            h.add(0xb00c);
            books_[loc]->side(s).for_each([&](Price p, const Level& l) {
                for (Slot i = l.head; i != kNil; i = pool_[i].next) {
                    h.add(pool_[i].id);
                    h.add(p.v);
                    h.add(pool_[i].qty);
                }
                return true;
            });
        }
    }
    return feed_.digest_extra(h);
}

}  // namespace titan::itch
