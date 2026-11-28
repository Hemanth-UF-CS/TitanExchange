#include <algorithm>

#include "engine_fixture.hpp"

namespace titan::test {

void EventAuditor::fail(const Event& e, const char* what) {
    if (problems_.size() < 20) problems_.push_back("seq " + std::to_string(e.seq) + ": " + what);
}

RestingOrder* EventAuditor::locate(const Event& e) {
    auto& v = books_[raw(e.symbol)].side[raw(e.side)];
    const auto it =
        std::find_if(v.begin(), v.end(), [&](const RestingOrder& o) { return o.id == e.order; });
    return it == v.end() ? nullptr : &*it;
}

void EventAuditor::on_event(const Event& e) {
    if (e.seq != last_seq_ + 1) fail(e, "event sequence not dense");
    last_seq_ = e.seq;
    if (e.kind == EventKind::Rejected || e.kind == EventKind::StateChanged) return;

    auto& side = books_[raw(e.symbol)].side[raw(e.side)];
    switch (e.kind) {
        case EventKind::Accepted: {
            if (!ledger_.try_emplace(raw(e.order)).second) fail(e, "order id reused");
            Ledger& l = ledger_[raw(e.order)];
            l.entered = l.open = e.qty;
            l.in_flight = true;
            taker_ = raw(e.order);
            break;
        }
        case EventKind::Executed: {
            if (side.empty() || side.front().id != e.order) {
                fail(e, "maker was not first in price-time priority");
                break;
            }
            RestingOrder& m = side.front();
            if (m.price != e.price) fail(e, "trade not at the resting price");
            if (e.qty == 0 || e.qty > m.qty) fail(e, "fill larger than resting quantity");
            m.qty -= e.qty;
            if (m.qty != e.leaves) fail(e, "maker leaves wrong");
            if (m.qty == 0) side.erase(side.begin());
            for (const std::uint64_t id : {raw(e.order), raw(e.contra)}) {
                Ledger& l = ledger_[id];
                if (l.open < e.qty) fail(e, "overfill");
                l.open -= e.qty;
                l.executed += e.qty;
            }
            if (raw(e.contra) != taker_) fail(e, "trade by an order that is not in flight");
            if (ledger_[raw(e.contra)].open != e.contra_leaves) fail(e, "taker leaves wrong");
            const std::int64_t q = e.side == Side::Buy ? std::int64_t{e.qty} : -std::int64_t{e.qty};
            net_[std::uint64_t{raw(e.client)} << 16 | raw(e.symbol)] += q;
            net_[std::uint64_t{raw(e.contra_client)} << 16 | raw(e.symbol)] -= q;
            break;
        }
        case EventKind::Rested: {
            Ledger& l = ledger_[raw(e.order)];
            if (l.open != e.leaves || e.leaves == 0) fail(e, "rested quantity wrong");
            l.in_flight = false;
            taker_ = 0;
            const auto it = std::find_if(side.begin(), side.end(), [&](const RestingOrder& o) {
                return better(e.side, e.price, o.price);
            });
            side.insert(it, RestingOrder{e.order, e.client, e.side, e.price, e.leaves});
            break;
        }
        case EventKind::Canceled: {
            Ledger& l = ledger_[raw(e.order)];
            if (l.open != e.qty) fail(e, "cancelled quantity is not the open quantity");
            l.canceled += l.open;
            l.open = 0;
            if (e.on_book) {
                RestingOrder* o = locate(e);
                if (o == nullptr) {
                    fail(e, "cancel of an order that is not on the book");
                } else {
                    side.erase(side.begin() + (o - side.data()));
                }
            } else {
                l.in_flight = false;
                taker_ = 0;
            }
            break;
        }
        case EventKind::Replaced: {
            RestingOrder* o = locate(e);
            if (o == nullptr) {
                fail(e, "replace of an order that is not on the book");
                break;
            }
            if (o->qty != e.contra_leaves) fail(e, "replace reports wrong previous quantity");
            Ledger& l = ledger_[raw(e.order)];
            if (e.kept) {
                if (o->price != e.price || e.leaves > o->qty) fail(e, "priority kept illegally");
                o->qty = e.leaves;
            } else {
                side.erase(side.begin() + (o - side.data()));
                l.in_flight = true;
                taker_ = raw(e.order);
            }
            // Book the size change as cancelled or newly entered quantity.
            if (e.leaves > l.open) {
                l.entered += e.leaves - l.open;
            } else {
                l.canceled += l.open - e.leaves;
            }
            l.open = e.leaves;
            break;
        }
        default:
            fail(e, "unexpected event");
            break;
    }
    const Ledger& l = ledger_[raw(e.order)];
    if (l.entered != l.executed + l.canceled + l.open) fail(e, "quantity not conserved");
}

void EventAuditor::finish_command() {
    Event e;
    e.seq = last_seq_;
    if (taker_ != 0) {
        const Ledger& l = ledger_[taker_];
        if (l.open != 0) fail(e, "order neither rested nor finished");
        taker_ = 0;
    }
    for (const Book& b : books_) {
        const auto& bids = b.side[0];
        const auto& asks = b.side[1];
        if (!bids.empty() && !asks.empty() && bids.front().price >= asks.front().price) {
            fail(e, "book is locked or crossed");
        }
    }
}

std::int64_t EventAuditor::net(ClientId c, SymbolId s) const {
    const auto it = net_.find(std::uint64_t{raw(c)} << 16 | raw(s));
    return it == net_.end() ? 0 : it->second;
}

std::vector<RestingOrder> EventAuditor::resting(SymbolId s, Side side) const {
    return books_[raw(s)].side[raw(side)];
}

}  // namespace titan::test
