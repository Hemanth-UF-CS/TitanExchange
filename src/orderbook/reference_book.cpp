#include "titan/orderbook/reference_book.hpp"

#include <iterator>

namespace titan {

void ReferenceBook::rest(const RestingOrder& o) {
    Queue& q = levels(o.side)[o.price];
    q.push_back(o);
    index_[raw(o.id)] = std::prev(q.end());
}

std::optional<RestingOrder> ReferenceBook::cancel(OrderId id) {
    const auto it = index_.find(raw(id));
    if (it == index_.end()) return std::nullopt;
    const RestingOrder o = *it->second;
    erase(id);
    return o;
}

bool ReferenceBook::reduce_to(OrderId id, Qty qty) {
    const auto it = index_.find(raw(id));
    if (it == index_.end() || qty == 0 || qty > it->second->qty) return false;
    it->second->qty = qty;
    return true;
}

std::optional<RestingOrder> ReferenceBook::find(OrderId id) const {
    const auto it = index_.find(raw(id));
    if (it == index_.end()) return std::nullopt;
    return *it->second;
}

std::optional<Price> ReferenceBook::best(Side s) const {
    const Levels& l = levels(s);
    if (l.empty()) return std::nullopt;
    return s == Side::Buy ? l.rbegin()->first : l.begin()->first;
}

std::vector<LevelView> ReferenceBook::depth(Side s, std::size_t max_levels) const {
    std::vector<LevelView> out;
    for_each(s, [&](const RestingOrder& o) {
        if (out.empty() || out.back().price != o.price) out.push_back({o.price, 0, 0});
        out.back().qty += o.qty;
        ++out.back().orders;
    });
    if (out.size() > max_levels) out.resize(max_levels);
    return out;
}

ReferenceBook::Queue* ReferenceBook::best_queue(Side s) {
    Levels& l = levels(s);
    if (l.empty()) return nullptr;
    return s == Side::Buy ? &l.rbegin()->second : &l.begin()->second;
}

void ReferenceBook::erase(OrderId id) {
    const auto it = index_.find(raw(id));
    const Queue::iterator node = it->second;
    Levels& l = levels(node->side);
    const auto level = l.find(node->price);
    level->second.erase(node);
    if (level->second.empty()) l.erase(level);
    index_.erase(it);
}

// Own orders never count towards the fill. Under CancelNewest and CancelBoth the incoming order
// dies at the first own order it reaches, so liquidity behind that point does not count either.
bool ReferenceBook::fok_can_fill(const IncomingOrder& in) const {
    QtySum available = 0;
    // Returns false when there is no point in looking at worse orders.
    const auto look_at = [&](const Queue& q) {
        for (const Order& o : q) {
            if (in.type == OrdType::Limit && !crosses(in.side, in.price, o.price)) return false;
            if (o.client == in.client && in.stp != StpPolicy::None) {
                if (in.stp != StpPolicy::CancelOldest) return false;
                continue;
            }
            available += o.qty;
            if (available >= in.qty) return false;
        }
        return true;
    };
    if (in.side == Side::Buy) {
        for (auto it = asks_.begin(); it != asks_.end() && look_at(it->second); ++it) {
        }
    } else {
        for (auto it = bids_.rbegin(); it != bids_.rend() && look_at(it->second); ++it) {
        }
    }
    return available >= in.qty;
}

}  // namespace titan
