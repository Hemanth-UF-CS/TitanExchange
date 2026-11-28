#pragma once

#include <vector>

#include "titan/orderbook/reference_book.hpp"

namespace titan::test {

struct Recorder {
    std::vector<Fill> fills;
    std::vector<RestingOrder> stp;
    void on_fill(const Fill& f) { fills.push_back(f); }
    void on_stp_cancel(const RestingOrder& r) { stp.push_back(r); }
};

struct ReferenceMaker {
    ReferenceBook book;
};

inline IncomingOrder limit(std::uint64_t id, Side s, std::int32_t px, Qty q, std::uint32_t client = 1) {
    IncomingOrder o;
    o.id = OrderId{id};
    o.client = ClientId{client};
    o.side = s;
    o.price = Price{px};
    o.qty = q;
    return o;
}
inline IncomingOrder market(std::uint64_t id, Side s, Qty q, std::uint32_t client = 1) {
    IncomingOrder o = limit(id, s, 0, q, client);
    o.type = OrdType::Market;
    return o;
}
inline IncomingOrder with(IncomingOrder o, Tif t) {
    o.tif = t;
    return o;
}
inline IncomingOrder with(IncomingOrder o, StpPolicy p) {
    o.stp = p;
    return o;
}

template <class Book>
std::vector<RestingOrder> orders(const Book& b, Side s) {
    std::vector<RestingOrder> out;
    b.for_each(s, [&](const RestingOrder& o) { out.push_back(o); });
    return out;
}

}  // namespace titan::test
