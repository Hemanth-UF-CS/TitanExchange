#include "titan/marketdata/itch/reference_builder.hpp"

namespace titan::itch {

void ReferenceBuilder::add(const Header& h, OrderRef ref, char side, std::uint32_t shares,
                           const Stock& stock, std::uint32_t price) {
    tick(h);
    Anomalies& a = feed_.anomalies;
    if (shares == 0) {
        ++a.zero_shares;
    } else if (price == 0) {
        ++a.zero_price;
    } else if (orders_.contains(ref)) {
        ++a.duplicate_ref;
    } else {
        stats_[h.locate].stock = stock;
        insert(h.locate, ref, side, shares, price);
    }
}

void ReferenceBuilder::insert(std::uint16_t locate, OrderRef ref, char side, std::uint32_t shares,
                              std::uint32_t price) {
    Book& b = books_[locate];
    Queue& q = side == 'B' ? b.bids[price] : b.asks[price];
    q.push_back({ref, shares});
    orders_[ref] = {locate, side, price, std::prev(q.end())};
}

ReferenceBuilder::OrderMap::iterator ReferenceBuilder::owned(const Header& h, OrderRef ref) {
    const auto it = orders_.find(ref);
    if (it == orders_.end()) {
        ++feed_.anomalies.unknown_order;
        return it;
    }
    if (it->second.locate != h.locate) {
        ++feed_.anomalies.locate_mismatch;
        return orders_.end();
    }
    return it;
}

void ReferenceBuilder::remove(OrderMap::iterator it) {
    const Where w = it->second;
    auto& side = w.side == 'B' ? books_[w.locate].bids : books_[w.locate].asks;
    const auto level = side.find(w.price);
    level->second.erase(w.it);
    if (level->second.empty()) side.erase(level);
    orders_.erase(it);
}

std::uint32_t ReferenceBuilder::reduce(const Header& h, OrderRef ref, std::uint32_t shares) {
    tick(h);
    const auto it = owned(h, ref);
    if (it == orders_.end()) return 0;
    if (shares == 0) {
        ++feed_.anomalies.zero_shares;
        return 0;
    }
    if (shares > it->second.it->shares) {
        ++feed_.anomalies.over_reduction;
        return 0;
    }
    const std::uint32_t price = it->second.price;
    it->second.it->shares -= shares;
    if (it->second.it->shares == 0) remove(it);
    return price;
}

void ReferenceBuilder::on(const OrderExecuted& m) {
    if (const std::uint32_t price = reduce(m.h, m.ref, m.shares); price != 0) {
        InstrumentStats& s = stats_[m.h.locate];
        s.volume += m.shares;
        ++s.executions;
        s.last_price = price;
    }
}

void ReferenceBuilder::on(const OrderExecutedPrice& m) {
    if (reduce(m.h, m.ref, m.shares) != 0 && m.printable == 'Y') {
        InstrumentStats& s = stats_[m.h.locate];
        s.volume += m.shares;
        ++s.executions;
        s.last_price = m.price;
    }
}

void ReferenceBuilder::on(const OrderDelete& m) {
    tick(m.h);
    if (const auto it = owned(m.h, m.ref); it != orders_.end()) remove(it);
}

void ReferenceBuilder::on(const OrderReplace& m) {
    tick(m.h);
    const auto it = owned(m.h, m.ref);
    if (it == orders_.end()) return;
    Anomalies& a = feed_.anomalies;
    if (m.shares == 0) {
        ++a.zero_shares;
    } else if (m.price == 0) {
        ++a.zero_price;
    } else if (orders_.contains(m.new_ref)) {
        ++a.duplicate_ref;
    } else {
        const char side = it->second.side;
        remove(it);
        insert(m.h.locate, m.new_ref, side, m.shares, m.price);
    }
}

void ReferenceBuilder::on(const Trade& m) {
    tick(m.h);
    InstrumentStats& s = stats_[m.h.locate];
    s.volume += m.shares;
    s.last_price = m.price;
}

void ReferenceBuilder::on(const CrossTrade& m) {
    tick(m.h);
    InstrumentStats& s = stats_[m.h.locate];
    s.cross_volume += m.shares;
    if (m.shares != 0) s.last_price = m.price;
}

void ReferenceBuilder::on(const BrokenTrade& m) {
    tick(m.h);
    ++feed_.broken_trades;
}

void ReferenceBuilder::on(const StockDirectory& m) {
    tick(m.h);
    stats_[m.h.locate].stock = m.stock;
}

void ReferenceBuilder::on(const TradingAction& m) {
    tick(m.h);
    stats_[m.h.locate].trading_state = m.state;
}

void ReferenceBuilder::on(const SystemEvent& m) {
    tick(m.h);
    feed_.system_event = m.code;
}

std::uint64_t ReferenceBuilder::digest() const {
    StateHash h;
    for (const auto& [loc, st] : stats_) {
        const auto book = books_.find(loc);
        if (book == books_.end() && st.stock[0] == ' ' && st.volume == 0 && st.cross_volume == 0) {
            continue;
        }
        h.add(std::size_t{loc});
        h.add(static_cast<std::uint8_t>(st.trading_state));
        h.add(st.executions);
        h.add(st.volume);
        h.add(st.cross_volume);
        h.add(st.last_price);
        if (book == books_.end()) continue;
        const auto level = [&](std::uint32_t price, const Queue& q) {
            for (const Order& o : q) {
                h.add(o.ref);
                h.add(price);
                h.add(o.shares);
            }
        };
        h.add(0xb00c);
        for (auto it = book->second.bids.rbegin(); it != book->second.bids.rend(); ++it) {
            level(it->first, it->second);
        }
        h.add(0xb00c);
        for (const auto& [p, q] : book->second.asks) level(p, q);
    }
    return feed_.digest_extra(h);
}

}  // namespace titan::itch
