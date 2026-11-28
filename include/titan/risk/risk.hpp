#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "titan/core/bytes.hpp"
#include "titan/core/hash.hpp"
#include "titan/core/types.hpp"
#include "titan/matching/event.hpp"

namespace titan {

struct ClientLimits {
    Qty max_order_qty{1'000'000};
    std::uint64_t max_notional{1'000'000'000'000'000ULL};  // price units * qty
    std::uint32_t max_open_orders{100'000};
    std::int64_t max_position{1'000'000'000};  // |net| in the worst case over open orders
};

// Pre-trade limits and the exposure bookkeeping behind them. Tables are dense in
// (client, symbol), allocated once. Client ids run from 0 to clients-1.
class RiskManager {
  public:
    RiskManager(std::span<const ClientLimits> limits, std::size_t symbols)
        : symbols_(symbols),
          limits_(limits.begin(), limits.end()),
          state_(limits.size()),
          exposure_(limits.size() * symbols) {}

    [[nodiscard]] bool known(ClientId c) const noexcept { return raw(c) < limits_.size(); }
    [[nodiscard]] bool enabled(ClientId c) const noexcept { return state_[raw(c)].enabled; }
    void set_enabled(ClientId c, bool on) noexcept { state_[raw(c)].enabled = on; }

    // `released` is open quantity on the same side that this order would free (replace).
    [[nodiscard]] Reason check(ClientId c, SymbolId s, Side side, Price px, Qty qty, Qty released,
                               bool is_new) const noexcept {
        const ClientLimits& lim = limits_[raw(c)];
        if (qty > lim.max_order_qty) return Reason::MaxOrderQty;
        // 2^31 * 2^32 cannot overflow 64 bits.
        if (static_cast<std::uint64_t>(px.v) * qty > lim.max_notional) return Reason::MaxNotional;
        if (is_new && state_[raw(c)].open_orders >= lim.max_open_orders) {
            return Reason::MaxOpenOrders;
        }
        const Exposure& e = exposure_[cell(c, s)];
        const std::int64_t signed_net = side == Side::Buy ? e.net : -e.net;
        const auto open = static_cast<std::int64_t>(e.open[raw(side)]) - released;
        if (signed_net + open + std::int64_t{qty} > lim.max_position) return Reason::PositionLimit;
        return Reason::None;
    }

    void on_rest(ClientId c, SymbolId s, Side side, Qty qty) noexcept {
        exposure_[cell(c, s)].open[raw(side)] += qty;
        ++state_[raw(c)].open_orders;
    }
    void on_unrest(ClientId c, SymbolId s, Side side, Qty qty) noexcept {
        exposure_[cell(c, s)].open[raw(side)] -= qty;
        --state_[raw(c)].open_orders;
    }
    void on_shrink(ClientId c, SymbolId s, Side side, Qty by) noexcept {
        exposure_[cell(c, s)].open[raw(side)] -= by;
    }
    void on_maker_fill(ClientId c, SymbolId s, Side side, Qty qty, bool gone) noexcept {
        Exposure& e = exposure_[cell(c, s)];
        e.open[raw(side)] -= qty;
        e.net += signed_qty(side, qty);
        if (gone) --state_[raw(c)].open_orders;
    }
    void on_taker_fill(ClientId c, SymbolId s, Side side, Qty qty) noexcept {
        exposure_[cell(c, s)].net += signed_qty(side, qty);
    }

    [[nodiscard]] std::int64_t net(ClientId c, SymbolId s) const noexcept {
        return exposure_[cell(c, s)].net;
    }
    [[nodiscard]] QtySum open(ClientId c, SymbolId s, Side side) const noexcept {
        return exposure_[cell(c, s)].open[raw(side)];
    }
    [[nodiscard]] std::uint32_t open_orders(ClientId c) const noexcept {
        return state_[raw(c)].open_orders;
    }
    [[nodiscard]] std::size_t clients() const noexcept { return limits_.size(); }

    void hash_into(StateHash& h) const;
    void hash_config(StateHash& h) const;
    // Only positions and enable flags are stored. Open quantities are rebuilt by re-resting orders.
    void save(ByteWriter& w) const;
    bool load(ByteReader& r);

  private:
    struct Exposure {
        std::int64_t net{0};
        QtySum open[2]{0, 0};
    };
    struct ClientState {
        std::uint32_t open_orders{0};
        bool enabled{true};
    };
    static std::int64_t signed_qty(Side s, Qty q) noexcept {
        return s == Side::Buy ? std::int64_t{q} : -std::int64_t{q};
    }
    [[nodiscard]] std::size_t cell(ClientId c, SymbolId s) const noexcept {
        return std::size_t{raw(c)} * symbols_ + raw(s);
    }

    std::size_t symbols_;
    std::vector<ClientLimits> limits_;
    std::vector<ClientState> state_;
    std::vector<Exposure> exposure_;
};

}  // namespace titan
