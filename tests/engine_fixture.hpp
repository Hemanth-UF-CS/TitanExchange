#pragma once

#include <unordered_map>
#include <vector>

#include "titan/matching/engine.hpp"
#include "titan/sim/workload.hpp"

namespace titan::test {

inline EngineConfig small_config(std::uint32_t symbols = 2, std::uint32_t clients = 4) {
    EngineConfig cfg;
    for (std::uint32_t i = 0; i < symbols; ++i) {
        InstrumentConfig ins;
        ins.name = "SYM" + std::to_string(i);
        ins.window = 256;
        cfg.instruments.push_back(ins);
    }
    cfg.clients.assign(clients, ClientLimits{});
    cfg.max_orders = 1U << 14;
    return cfg;
}

struct Collect {
    std::vector<Event> events;
    void on_event(const Event& e) { events.push_back(e); }
    [[nodiscard]] const Event& last() const { return events.back(); }
};

inline Command new_order(std::uint32_t client, Side side, std::int32_t px, Qty qty,
                         Tif tif = Tif::Day, std::uint16_t symbol = 0) {
    Command c;
    c.kind = CommandKind::New;
    c.client = ClientId{client};
    c.side = side;
    c.price = Price{px};
    c.qty = qty;
    c.tif = tif;
    c.symbol = SymbolId{symbol};
    return c;
}
inline Command cancel(std::uint32_t client, std::uint64_t id, std::uint16_t symbol = 0) {
    Command c;
    c.kind = CommandKind::Cancel;
    c.client = ClientId{client};
    c.order = OrderId{id};
    c.symbol = SymbolId{symbol};
    return c;
}
inline Command replace(std::uint32_t client, std::uint64_t id, std::int32_t px, Qty qty) {
    Command c = cancel(client, id);
    c.kind = CommandKind::Replace;
    c.price = Price{px};
    c.qty = qty;
    return c;
}

// Rebuilds order state from the event stream alone and checks it as it goes: sequence density,
// quantity conservation, price-time priority, positions.
class EventAuditor {
  public:
    explicit EventAuditor(std::size_t symbols) : books_(symbols) {}

    void on_event(const Event& e);
    void finish_command();  // call after each command
    [[nodiscard]] const std::vector<std::string>& problems() const { return problems_; }
    [[nodiscard]] std::int64_t net(ClientId c, SymbolId s) const;
    // Priority-ordered resting orders as the event stream implies them.
    [[nodiscard]] std::vector<RestingOrder> resting(SymbolId s, Side side) const;

  private:
    struct Ledger {  // entered == executed + canceled + open
        std::uint64_t entered{0};
        std::uint64_t executed{0};
        std::uint64_t canceled{0};
        std::uint64_t open{0};
        bool in_flight{false};
    };
    struct Book {
        std::vector<RestingOrder> side[2];  // best first
    };
    void fail(const Event& e, const char* what);
    RestingOrder* locate(const Event& e);

    std::vector<Book> books_;
    std::unordered_map<std::uint64_t, Ledger> ledger_;
    std::unordered_map<std::uint64_t, std::int64_t> net_;
    std::vector<std::string> problems_;
    SeqNo last_seq_{0};
    std::uint64_t taker_{0};
};

}  // namespace titan::test
