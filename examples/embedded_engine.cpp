// The engine as a library: no threads, no sockets, events through a callback.
#include <cstdio>

#include "titan/matching/engine.hpp"

using namespace titan;

namespace {

struct Printer {
    void on_event(const Event& e) const {
        const char* names[] = {"?",        "accepted", "rejected", "rested",
                               "executed", "canceled", "replaced", "state"};
        std::printf("  #%llu %-8s order %llu  %.4f  qty %u  leaves %u\n",
                    static_cast<unsigned long long>(e.seq), names[raw(e.kind)],
                    static_cast<unsigned long long>(raw(e.order)), e.price.v / 1e4, e.qty,
                    e.leaves);
    }
};

Command order(std::uint32_t client, Side side, std::int32_t price, Qty qty, Tif tif = Tif::Day) {
    Command c;
    c.client = ClientId{client};
    c.side = side;
    c.price = Price{price};
    c.qty = qty;
    c.tif = tif;
    return c;
}

}  // namespace

int main() {
    EngineConfig cfg;
    cfg.instruments.push_back({});
    cfg.clients.resize(2);
    cfg.max_orders = 1024;
    FlatEngine engine(cfg);
    Printer out;

    std::puts("two sells rest at 100.00 and 100.01");
    engine.process(order(0, Side::Sell, 1'000'000, 50), out);
    engine.process(order(0, Side::Sell, 1'000'100, 50), out);
    std::puts("buy 70 up to 100.01 takes the better price first");
    engine.process(order(1, Side::Buy, 1'000'100, 70), out);
    std::puts("fill-or-kill for more than is left");
    engine.process(order(1, Side::Buy, 1'000'100, 31, Tif::Fok), out);

    for (const LevelView& l : engine.book(SymbolId{0}).depth(Side::Sell, 5)) {
        std::printf("ask %.4f x %llu\n", l.price.v / 1e4, static_cast<unsigned long long>(l.qty));
    }
    std::printf("state %016llx\n", static_cast<unsigned long long>(engine.state_hash()));
    return 0;
}
