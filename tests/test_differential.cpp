#include <doctest/doctest.h>

#include <array>
#include <cstdlib>

#include "alloc_hook.hpp"
#include "engine_fixture.hpp"

using namespace titan;
using namespace titan::test;

namespace {

// TITAN_SEED reruns one failing seed; TITAN_OPS scales the run.
std::uint64_t env(const char* name, std::uint64_t fallback) {
    const char* v = std::getenv(name);  // NOLINT(concurrency-mt-unsafe)
    return v != nullptr ? std::strtoull(v, nullptr, 10) : fallback;
}

struct HashSink {
    StateHash h;
    void on_event(const Event& e) { hash_into(h, e); }
};

bool same(const Event& a, const Event& b) {
    StateHash x;
    StateHash y;
    hash_into(x, a);
    hash_into(y, b);
    return x.value() == y.value();
}

struct Scenario {
    std::string name;
    StpPolicy stp;
    std::uint32_t band_bps;
    std::uint32_t window;
    sim::WorkloadConfig w;
};

std::vector<Scenario> scenarios() {
    std::vector<Scenario> out;
    sim::WorkloadConfig base;
    base.symbols = 3;
    base.clients = 5;
    base.target_open = 300;
    base.pct_garbage = 5;
    out.push_back({"cancel-newest", StpPolicy::CancelNewest, 0, 256, base});
    out.push_back({"cancel-oldest", StpPolicy::CancelOldest, 500, 256, base});
    out.push_back({"cancel-both", StpPolicy::CancelBoth, 0, 1024, base});
    out.push_back({"no-stp", StpPolicy::None, 0, 4096, base});

    sim::WorkloadConfig fast = base;  // price runs away from the window constantly
    fast.walk_every = 1;
    fast.target_open = 60;
    out.push_back({"fast-market", StpPolicy::CancelOldest, 0, 64, fast});

    sim::WorkloadConfig crossy = base;
    crossy.pct_aggressive = 40;
    crossy.pct_fok = 15;
    crossy.pct_ioc = 15;
    crossy.clients = 3;
    out.push_back({"crossing", StpPolicy::CancelBoth, 0, 128, crossy});

    sim::WorkloadConfig sparse = base;
    sparse.pct_far = 40;
    out.push_back({"sparse", StpPolicy::CancelNewest, 0, 64, sparse});
    return out;
}

}  // namespace

TEST_CASE("flat engine is indistinguishable from the reference engine") {
    const std::uint64_t first = env("TITAN_SEED", 1);
    const std::uint64_t seeds = env("TITAN_SEED", 0) != 0 ? 1 : 3;
    const std::uint64_t ops = env("TITAN_OPS", 60'000);
    std::array<std::uint64_t, raw(Reason::NotOwner) + 1> reasons{};
    for (Scenario& sc : scenarios()) {
        for (std::uint64_t seed = first; seed < first + seeds; ++seed) {
            CAPTURE(sc.name);
            CAPTURE(seed);
            EngineConfig cfg = small_config(sc.w.symbols, sc.w.clients);
            for (auto& ins : cfg.instruments) {
                ins.stp = sc.stp;
                ins.band_bps = sc.band_bps;
                ins.window = sc.window;
            }
            for (auto& c : cfg.clients) {
                c.max_position = 20'000;
                c.max_notional = 1'000'000ULL * 495;
            }
            cfg.clients[0].max_open_orders = 60;
            cfg.instruments[2].lot = 2;
            cfg.max_orders = 500;  // low enough that BookFull happens
            FlatEngine flat(cfg);
            ReferenceEngine ref(cfg);
            sc.w.seed = seed;
            sim::Workload w(sc.w);
            EventAuditor audit(sc.w.symbols);
            std::uint64_t trades = 0;

            for (std::uint64_t i = 0; i < ops; ++i) {
                const Command c = w.next();
                Collect a;
                Collect b;
                flat.process(c, a);
                ref.process(c, b);
                REQUIRE(a.events.size() == b.events.size());
                for (std::size_t k = 0; k < a.events.size(); ++k) {
                    REQUIRE(same(a.events[k], b.events[k]));
                    audit.on_event(a.events[k]);
                    w.on_event(a.events[k]);
                    trades += a.events[k].kind == EventKind::Executed;
                    ++reasons[raw(a.events[k].reason)];
                }
                audit.finish_command();
                REQUIRE(audit.problems().empty());
                if (i % 5'000 == 0 || i + 1 == ops) {
                    REQUIRE(flat.state_hash() == ref.state_hash());
                    for (std::uint32_t s = 0; s < sc.w.symbols; ++s) {
                        const SymbolId sym{static_cast<std::uint16_t>(s)};
                        REQUIRE(flat.book(sym).valid());
                        for (const Side side : {Side::Buy, Side::Sell}) {
                            std::vector<RestingOrder> got;
                            flat.book(sym).for_each(
                                side, [&](const RestingOrder& o) { got.push_back(o); });
                            REQUIRE(got == audit.resting(sym, side));
                            REQUIRE(flat.book(sym).depth(side, 1000) ==
                                    ref.book(sym).depth(side, 1000));
                        }
                        for (std::uint32_t cl = 0; cl < sc.w.clients; ++cl) {
                            const std::int64_t net = flat.risk().net(ClientId{cl}, sym);
                            REQUIRE(net == audit.net(ClientId{cl}, sym));
                            REQUIRE(std::abs(net) <= 20'000);
                        }
                    }
                }
            }
            CHECK(trades > ops / 50);
        }
    }
    // Guards against the workload decaying into something that no longer exercises the engine.
    for (std::size_t r = 0; r < reasons.size(); ++r) {
        CAPTURE(r);
        CHECK(reasons[r] > 0);
    }
}

TEST_CASE("replaying the same commands gives the same events and state") {
    EngineConfig cfg = small_config(4, 8);
    cfg.max_orders = 1U << 15;
    std::vector<Command> commands;
    std::uint64_t events0 = 0;
    std::uint64_t state0 = 0;
    for (int run = 0; run < 3; ++run) {
        FlatEngine e(cfg);
        HashSink h;
        if (run == 0) {
            sim::Workload w({});
            struct Tee {
                HashSink& h;
                sim::Workload& w;
                void on_event(const Event& ev) {
                    h.on_event(ev);
                    w.on_event(ev);
                }
            } tee{h, w};
            for (int i = 0; i < 100'000; ++i) {
                commands.push_back(w.next());
                e.process(commands.back(), tee);
            }
            events0 = h.h.value();
            state0 = e.state_hash();
        } else {
            for (const Command& c : commands) e.process(c, h);
            CHECK(h.h.value() == events0);
            CHECK(e.state_hash() == state0);
        }
    }
    // Pinned so that a change in semantics, or a platform difference, cannot go unnoticed.
    CHECK(events0 == 7974334757141511768ULL);
    CHECK(state0 == 17547556485461021439ULL);
}

TEST_CASE("matching path does not allocate after construction") {
    EngineConfig cfg = small_config(4, 8);
    for (auto& ins : cfg.instruments) {
        ins.window = 1024;
        ins.sparse_reserve = 4096;
    }
    cfg.max_orders = 1U << 15;
    std::vector<Command> commands;
    {
        FlatEngine e(cfg);
        sim::Workload w({});
        for (int i = 0; i < 200'000; ++i) {
            commands.push_back(w.next());
            e.process(commands.back(), w);
        }
    }
    FlatEngine e(cfg);
    HashSink sink;
    const std::uint64_t before = allocations();
    for (const Command& c : commands) e.process(c, sink);
    CHECK(allocations() - before == 0);

    // Control: the hook does see the reference book.
    ReferenceEngine ref(cfg);
    const std::uint64_t ref_before = allocations();
    for (const Command& c : commands) ref.process(c, sink);
    if (kCountsAllocations) CHECK(allocations() - ref_before > 100'000);
}
