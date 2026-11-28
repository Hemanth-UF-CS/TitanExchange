#include "titan/risk/risk.hpp"

namespace titan {

void RiskManager::hash_into(StateHash& h) const {
    for (const ClientState& c : state_) {
        h.add(c.open_orders);
        h.add(c.enabled);
    }
    for (const Exposure& e : exposure_) {
        h.add(e.net);
        h.add(e.open[0]);
        h.add(e.open[1]);
    }
}

void RiskManager::hash_config(StateHash& h) const {
    h.add(limits_.size());
    for (const ClientLimits& l : limits_) {
        h.add(l.max_order_qty);
        h.add(l.max_notional);
        h.add(l.max_open_orders);
        h.add(l.max_position);
    }
}

void RiskManager::save(ByteWriter& w) const {
    for (const ClientState& c : state_) w.put(static_cast<std::uint8_t>(c.enabled));
    for (const Exposure& e : exposure_) w.put(static_cast<std::uint64_t>(e.net));
}

bool RiskManager::load(ByteReader& r) {
    for (ClientState& c : state_) c.enabled = r.get<std::uint8_t>() != 0;
    for (Exposure& e : exposure_) e.net = static_cast<std::int64_t>(r.get<std::uint64_t>());
    return r.ok();
}

}  // namespace titan
