#include "titan/marketdata/itch/generator.hpp"

#include <algorithm>

namespace titan::itch {

namespace {
Stock make_stock(unsigned i) {
    // ZQ prefix keeps clear of anything that looks like a real ticker.
    Stock s{{'Z', 'Q', ' ', ' ', ' ', ' ', ' ', ' '}};
    s[2] = static_cast<char>('A' + i / 26 % 26);
    s[3] = static_cast<char>('A' + i % 26);
    return s;
}
constexpr Alpha4 kMpid{{'S', 'Y', 'N', 'T'}};
}  // namespace

Generator::Generator(const GeneratorConfig& cfg)
    : cfg_(cfg), rng_(cfg.seed), syms_(std::size_t{cfg.symbols} + 1), ref_(cfg.first_ref) {
    for (std::uint16_t i = 1; i <= cfg.symbols; ++i) {
        Sym& s = syms_[i];
        s.stock = make_stock(i - 1U);
        // One in eight trades below a dollar on a sub-penny grid.
        s.tick = i % 8 == 0 ? 1 : 100;
        s.mid = i % 8 == 0 ? 5'000 + rng_.below(4'000) : (1'000 + rng_.below(40'000)) * 100;
    }
}

template <class M>
void Generator::emit(std::vector<std::byte>& out, M m, std::uint16_t locate) {
    now_ += 1 + rng_.below(40'000'000) / (1 + rng_.below(2'000));
    m.h.locate = locate;
    m.h.tracking = tracking_++;
    m.h.timestamp = std::min(now_, kNanosPerDay - 1);
    const std::size_t at = out.size();
    out.resize(at + 2 + M::kSize);
    store_be(out.data() + at, static_cast<std::uint16_t>(M::kSize));
    write_message(out.data() + at + 2, m);
    ++emitted_;
}

bool Generator::step(std::vector<std::byte>& out) {
    if (phase_ == 0) {
        opening(out);
        phase_ = 1;
        return true;
    }
    if (phase_ == 1) {
        flow(out);
        if (emitted_ >= cfg_.messages) phase_ = 2;
        return true;
    }
    if (phase_ == 2) {
        closing(out);
        phase_ = 3;
    }
    return false;
}

void Generator::opening(std::vector<std::byte>& out) {
    SystemEvent e;
    e.code = 'O';
    emit(out, e, 0);
    for (std::uint16_t i = 1; i <= cfg_.symbols; ++i) {
        StockDirectory d;
        d.stock = syms_[i].stock;
        d.market_category = 'Q';
        d.financial_status = 'N';
        d.round_lot = 100;
        d.round_lots_only = 'N';
        d.classification = 'C';
        d.sub_type = {{'Z', ' '}};
        d.authenticity = 'T';  // flagged as test instruments
        d.short_sale_threshold = 'N';
        d.ipo_flag = 'N';
        d.luld_tier = '1';
        d.etp_flag = 'N';
        d.inverse = 'N';
        emit(out, d, i);
    }
    for (std::uint16_t i = 1; i <= cfg_.symbols; ++i) {
        TradingAction a;
        a.stock = syms_[i].stock;
        a.state = 'T';
        a.reserved = ' ';
        a.reason = {{' ', ' ', ' ', ' '}};
        emit(out, a, i);
        RegSho r;
        r.stock = syms_[i].stock;
        r.action = '0';
        emit(out, r, i);
        MarketParticipantPosition p;
        p.mpid = kMpid;
        p.stock = syms_[i].stock;
        p.primary = 'Y';
        p.mode = 'N';
        p.state = 'A';
        emit(out, p, i);
    }
    MwcbDecline v;
    v.level1 = 400'000'000'000ULL;
    v.level2 = 350'000'000'000ULL;
    v.level3 = 300'000'000'000ULL;
    emit(out, v, 0);
    for (const char c : {'S', 'Q'}) {
        e.code = c;
        emit(out, e, 0);
    }
}

void Generator::closing(std::vector<std::byte>& out) {
    for (std::uint16_t i = 1; i <= cfg_.symbols; ++i) {
        CrossTrade q;
        q.stock = syms_[i].stock;
        q.shares = rng_.below(1'000'000);
        q.price = syms_[i].mid;
        q.match = ++match_;
        q.cross_type = 'C';
        emit(out, q, i);
    }
    SystemEvent e;
    for (const char c : {'M', 'E', 'C'}) {
        e.code = c;
        emit(out, e, 0);
    }
}

void Generator::flow(std::vector<std::byte>& out) {
    const auto locate = static_cast<std::uint16_t>(1 + rng_.below(cfg_.symbols));
    Sym& s = syms_[locate];
    if (rng_.below(40) == 0) {
        s.mid += rng_.chance(50) ? s.tick : -s.tick;
        s.mid = std::max(s.mid, 200 * s.tick);
    }
    if (rng_.below(2'000) == 0) return rare(out, locate);

    const bool full = s.live.size() > cfg_.target_open;
    const std::uint32_t roll = rng_.below(100);
    if (s.live.empty() || roll < (full ? 30U : 55U)) return add(out, locate);
    if (roll < (full ? 80U : 85U)) return shrink(out, locate);
    return take(out, locate);
}

std::uint32_t Generator::passive_price(Sym& s, char side) {
    std::int64_t offset = 1 + rng_.geometric(2, 100);
    if (rng_.below(50) == 0) offset += rng_.below(2'000);
    std::int64_t px = std::int64_t{s.mid} + (side == 'B' ? -offset : offset) * s.tick;
    // Occasional sub-penny price on a penny instrument.
    if (s.tick == 100 && rng_.below(200) == 0) px += 50;
    if (side == 'B' && !s.asks.empty()) {
        px = std::min<std::int64_t>(px, std::int64_t{s.asks.begin()->first} - s.tick);
    }
    if (side == 'S' && !s.bids.empty()) {
        px = std::max<std::int64_t>(px, std::int64_t{s.bids.rbegin()->first} + s.tick);
    }
    return static_cast<std::uint32_t>(std::clamp<std::int64_t>(px, 1, kMaxPrice));
}

void Generator::add(std::vector<std::byte>& out, std::uint16_t locate) {
    Sym& s = syms_[locate];
    const char side = rng_.chance(50) ? 'B' : 'S';
    const Live o{next_ref(), 100 * (1 + rng_.below(10)) - rng_.below(2) * rng_.below(99),
                 passive_price(s, side), side};
    if (side == 'S' && !s.bids.empty() && o.price <= s.bids.rbegin()->first) return;
    if (side == 'B' && !s.asks.empty() && o.price >= s.asks.begin()->first) return;
    const auto fill = [&](auto& m) {
        m.ref = o.ref;
        m.side = o.side;
        m.shares = o.shares;
        m.stock = s.stock;
        m.price = o.price;
    };
    if (rng_.chance(10)) {
        AddOrderMpid m;
        fill(m);
        m.mpid = kMpid;
        emit(out, m, locate);
    } else {
        AddOrder m;
        fill(m);
        emit(out, m, locate);
    }
    s.live.push_back(o);
    (side == 'B' ? s.bids : s.asks)[o.price].push_back(o.ref);
}

void Generator::erase(Sym& s, std::size_t i) {
    const Live o = s.live[i];
    auto& side = o.side == 'B' ? s.bids : s.asks;
    const auto level = side.find(o.price);
    level->second.erase(std::find(level->second.begin(), level->second.end(), o.ref));
    if (level->second.empty()) side.erase(level);
    s.live[i] = s.live.back();
    s.live.pop_back();
}

void Generator::shrink(std::vector<std::byte>& out, std::uint16_t locate) {
    Sym& s = syms_[locate];
    const auto size = static_cast<std::uint32_t>(s.live.size());
    const std::uint32_t back = std::min(rng_.geometric(4, 1U << 16), size - 1);
    const std::size_t i = rng_.chance(70) ? size - 1 - back : rng_.below(size);
    Live& o = s.live[i];
    const std::uint32_t roll = rng_.below(100);
    if (roll < 15 && o.shares > 1) {
        OrderCancel m;
        m.ref = o.ref;
        m.shares = 1 + rng_.below(o.shares - 1);
        o.shares -= m.shares;
        emit(out, m, locate);
    } else if (roll < 35) {
        OrderReplace m;
        m.ref = o.ref;
        m.new_ref = next_ref();
        m.shares = 100 * (1 + rng_.below(10));
        const char side = o.side;
        erase(s, i);
        m.price = passive_price(s, side);
        emit(out, m, locate);
        s.live.push_back({m.new_ref, m.shares, m.price, side});
        (side == 'B' ? s.bids : s.asks)[m.price].push_back(m.new_ref);
    } else {
        OrderDelete m;
        m.ref = o.ref;
        erase(s, i);
        emit(out, m, locate);
    }
}

void Generator::take(std::vector<std::byte>& out, std::uint16_t locate) {
    Sym& s = syms_[locate];
    const bool hit_bid = s.asks.empty() || (!s.bids.empty() && rng_.chance(50));
    if (rng_.chance(20)) {  // match against hidden liquidity, no book effect
        Trade t;
        t.side = 'B';
        t.shares = 100 * (1 + rng_.below(5));
        t.stock = s.stock;
        t.price = s.mid;
        t.match = ++match_;
        return emit(out, t, locate);
    }
    const OrderRef ref = hit_bid ? s.bids.rbegin()->second.front() : s.asks.begin()->second.front();
    const auto it =
        std::find_if(s.live.begin(), s.live.end(), [&](const Live& o) { return o.ref == ref; });
    const std::uint32_t shares = rng_.chance(50) ? it->shares : 1 + rng_.below(it->shares);
    if (rng_.chance(10)) {
        OrderExecutedPrice m;
        m.ref = ref;
        m.shares = shares;
        m.match = ++match_;
        m.printable = rng_.chance(80) ? 'Y' : 'N';
        m.price = it->price + s.tick;
        emit(out, m, locate);
    } else {
        OrderExecuted m;
        m.ref = ref;
        m.shares = shares;
        m.match = ++match_;
        emit(out, m, locate);
    }
    it->shares -= shares;
    if (it->shares == 0) erase(s, static_cast<std::size_t>(it - s.live.begin()));
}

void Generator::rare(std::vector<std::byte>& out, std::uint16_t locate) {
    Sym& s = syms_[locate];
    switch (rng_.below(10)) {
        case 0:
        case 1: {
            TradingAction a;
            a.stock = s.stock;
            a.reserved = ' ';
            a.reason = {{'T', '1', ' ', ' '}};
            a.state = 'H';
            emit(out, a, locate);
            a.state = 'T';
            emit(out, a, locate);
            return;
        }
        case 2: {
            OperationalHalt h;
            h.stock = s.stock;
            h.market = 'Q';
            h.action = 'H';
            emit(out, h, locate);
            h.action = 'T';
            emit(out, h, locate);
            return;
        }
        case 3: {
            BrokenTrade b;
            b.match = match_ == 0 ? 1 : 1 + rng_.below(static_cast<std::uint32_t>(match_));
            return emit(out, b, locate);
        }
        case 4: {
            NetOrderImbalance n;
            n.paired = rng_.below(100'000);
            n.imbalance = rng_.below(10'000);
            n.direction = 'B';
            n.stock = s.stock;
            n.far_price = n.near_price = n.reference = s.mid;
            n.cross_type = 'O';
            n.variation = 'L';
            return emit(out, n, locate);
        }
        case 5: {
            RetailInterest r;
            r.stock = s.stock;
            r.flag = 'A';
            return emit(out, r, locate);
        }
        case 6: {
            LuldCollar j;
            j.stock = s.stock;
            j.reference = s.mid;
            j.upper = s.mid + s.mid / 10;
            j.lower = s.mid - s.mid / 10;
            return emit(out, j, locate);
        }
        case 7: {
            IpoQuotingPeriod k;
            k.stock = s.stock;
            k.release_time = 9 * 3600 + 1800;
            k.qualifier = 'A';
            k.price = s.mid;
            return emit(out, k, 0);
        }
        case 8: {
            MwcbStatus w;
            w.level = '1';
            return emit(out, w, 0);
        }
        default: {
            DirectListing o;
            o.stock = s.stock;
            o.eligible = 'Y';
            o.min_price = s.mid - s.mid / 5;
            o.max_price = s.mid + s.mid / 5 * 4;
            o.near_price = s.mid;
            o.near_time = now_;
            o.lower_collar = s.mid - s.mid / 10;
            o.upper_collar = s.mid + s.mid / 10;
            return emit(out, o, locate);
        }
    }
}

}  // namespace titan::itch
