#include "titan/sim/workload.hpp"

#include <algorithm>

namespace titan::sim {

Workload::Workload(const WorkloadConfig& cfg)
    : cfg_(cfg), rng_(cfg.seed), mid_(cfg.symbols, cfg.start_price), live_(cfg.symbols) {}

Command Workload::next() {
    ++n_;
    const auto sym = rng_.below(cfg_.symbols);
    const SymbolId s{static_cast<std::uint16_t>(sym)};
    if (n_ % cfg_.walk_every == 0) {
        const std::int32_t step = rng_.chance(50) ? cfg_.tick : -cfg_.tick;
        mid_[sym] = std::max(mid_[sym] + step, 100 * cfg_.tick);
    }
    if (cfg_.pct_garbage != 0 && rng_.chance(cfg_.pct_garbage)) return make_garbage(s);

    const std::vector<Live>& live = live_[sym];
    if (!live.empty() && rng_.chance(cfg_.pct_replace)) {
        const Live& o = live[rng_.below(static_cast<std::uint32_t>(live.size()))];
        Command c;
        c.kind = CommandKind::Replace;
        c.ts = n_;
        c.symbol = s;
        c.client = o.client;
        c.order = o.id;
        const bool shrink = o.qty > 1 && rng_.chance(50);
        c.price = shrink
                      ? o.price
                      : Price{o.price.v + cfg_.tick * static_cast<std::int32_t>(rng_.range(-3, 3))};
        c.qty = shrink ? 1 + rng_.below(o.qty) : 1 + rng_.below(500);
        return c;
    }
    const std::uint32_t pct_cancel = live.size() > cfg_.target_open ? 62 : 25;
    if (!live.empty() && rng_.chance(pct_cancel)) {
        // Mostly recent orders, which is what real cancel traffic looks like.
        const auto size = static_cast<std::uint32_t>(live.size());
        const std::uint32_t back = std::min(rng_.geometric(5, 1U << 20), size - 1);
        const Live& o = rng_.chance(70) ? live[size - 1 - back] : live[rng_.below(size)];
        Command c;
        c.kind = CommandKind::Cancel;
        c.ts = n_;
        c.symbol = s;
        c.client = o.client;
        c.order = o.id;
        return c;
    }
    return make_new(s);
}

Command Workload::make_new(SymbolId s) {
    Command c;
    c.kind = CommandKind::New;
    c.ts = n_;
    c.token = n_;
    c.symbol = s;
    c.client = ClientId{rng_.below(cfg_.clients)};
    c.side = rng_.chance(50) ? Side::Buy : Side::Sell;
    c.qty = 1 + rng_.below(500);
    const std::int32_t mid = mid_[raw(s)];
    if (rng_.chance(cfg_.pct_market)) {
        c.type = OrdType::Market;
        c.tif = Tif::Ioc;
        return c;
    }
    std::int32_t offset = 1 + static_cast<std::int32_t>(rng_.geometric(3, 60));
    if (rng_.chance(cfg_.pct_far)) offset += 2'000 + static_cast<std::int32_t>(rng_.below(2'000));
    if (rng_.chance(cfg_.pct_aggressive)) offset = -static_cast<std::int32_t>(rng_.below(4)) - 1;
    const std::int32_t px =
        c.side == Side::Buy ? mid - offset * cfg_.tick : mid + offset * cfg_.tick;
    c.price = Price{std::max(px, cfg_.tick)};
    const std::uint32_t roll = rng_.below(100);
    if (roll < cfg_.pct_ioc) {
        c.tif = Tif::Ioc;
    } else if (roll < cfg_.pct_ioc + cfg_.pct_fok) {
        c.tif = Tif::Fok;
    }
    if (c.tif != Tif::Day) {
        // Make them reach across so they have a chance of doing something.
        const std::int32_t reach = static_cast<std::int32_t>(rng_.below(6)) * cfg_.tick;
        c.price = Price{c.side == Side::Buy ? mid + reach : std::max(mid - reach, cfg_.tick)};
    }
    return c;
}

Command Workload::make_garbage(SymbolId s) {
    Command c = make_new(s);
    switch (rng_.below(14)) {
        case 0:
            c.symbol = SymbolId{static_cast<std::uint16_t>(cfg_.symbols + rng_.below(5))};
            break;
        case 1:
            c.client = ClientId{cfg_.clients + rng_.below(5)};
            break;
        case 2:
            c.price = Price{-c.price.v};
            break;
        case 3:
            c.price = Price{c.price.v + 1};
            break;
        case 4:
            c.qty = 0;
            break;
        case 5:
            c.qty = 0xffff'ffffU;
            break;
        case 6:
            c.kind = static_cast<CommandKind>(6 + rng_.below(250));
            break;
        case 7:
            c.side = static_cast<Side>(2 + rng_.below(200));
            break;
        case 8:
            c.tif = static_cast<Tif>(3 + rng_.below(200));
            break;
        case 9:
            c.kind = CommandKind::Cancel;
            c.order = OrderId{rng_.next()};
            break;
        case 10:
            c.kind = CommandKind::Cancel;
            if (!live_[raw(s)].empty()) {
                const Live& o = live_[raw(s)].front();
                c.order = o.id;
                c.client = ClientId{(raw(o.client) + 1) % cfg_.clients};
            }
            break;
        // Switch things off now and then, but back on far more often, or the rest of the run
        // degenerates into rejects.
        case 11:
            c.kind = CommandKind::SetClient;
            c.arg = rng_.chance(90) ? 1 : 0;
            break;
        case 12:
            c.kind = CommandKind::SetState;
            c.arg = rng_.chance(90) ? 0 : static_cast<std::uint8_t>(1 + rng_.below(3));
            break;
        default:
            c.kind = CommandKind::Replace;
            c.order = OrderId{rng_.below(1000)};
            break;
    }
    return c;
}

void Workload::on_event(const Event& e) {
    if (raw(e.symbol) >= live_.size()) return;
    switch (e.kind) {
        case EventKind::Rested:
            pos_[raw(e.order)] = live_[raw(e.symbol)].size();
            live_[raw(e.symbol)].push_back({e.order, e.client, e.price, e.leaves});
            break;
        case EventKind::Executed:
            if (e.leaves == 0) {
                drop(e.symbol, e.order);
            } else if (const auto it = pos_.find(raw(e.order)); it != pos_.end()) {
                live_[raw(e.symbol)][it->second].qty = e.leaves;
            }
            break;
        case EventKind::Canceled:
            if (e.on_book) drop(e.symbol, e.order);
            break;
        case EventKind::Replaced:
            if (!e.kept) {
                drop(e.symbol, e.order);
            } else if (const auto it = pos_.find(raw(e.order)); it != pos_.end()) {
                live_[raw(e.symbol)][it->second].qty = e.leaves;
            }
            break;
        default:
            break;
    }
}

void Workload::drop(SymbolId s, OrderId id) {
    const auto it = pos_.find(raw(id));
    if (it == pos_.end()) return;
    std::vector<Live>& v = live_[raw(s)];
    const std::size_t i = it->second;
    pos_.erase(it);
    if (i + 1 != v.size()) {
        v[i] = v.back();
        pos_[raw(v[i].id)] = i;
    }
    v.pop_back();
}

}  // namespace titan::sim
