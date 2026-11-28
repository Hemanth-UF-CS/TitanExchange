#include "alloc_hook.hpp"
#include "harness.hpp"
#include "titan/matching/engine.hpp"
#include "titan/sim/workload.hpp"

namespace titan::bench {

namespace {

constexpr std::size_t kBatch = 32;

EngineConfig config(std::uint32_t symbols, std::uint32_t clients) {
    EngineConfig cfg;
    for (std::uint32_t i = 0; i < symbols; ++i) {
        InstrumentConfig ins;
        ins.name = "BENCH" + std::to_string(i);
        ins.window = 4096;
        ins.sparse_reserve = 8192;
        cfg.instruments.push_back(ins);
    }
    ClientLimits lim;
    lim.max_open_orders = 1U << 30;
    lim.max_position = 1LL << 50;
    cfg.clients.assign(clients, lim);
    cfg.max_orders = 1U << 18;
    return cfg;
}

// Order-sensitive consumption of every event, so nothing can be optimized away.
struct CheapSink {
    std::uint64_t acc{0};
    void on_event(const Event& e) noexcept { acc = acc * 31 + e.seq + e.leaves + raw(e.order); }
};

struct LastOrder {
    OrderId id{};
    std::uint64_t acc{0};
    void on_event(const Event& e) noexcept {
        id = e.order;
        acc += e.seq;
    }
};

Command new_cmd(std::uint32_t client, Side side, std::int32_t px, Qty qty, Tif tif = Tif::Day) {
    Command c;
    c.kind = CommandKind::New;
    c.client = ClientId{client};
    c.side = side;
    c.price = Price{px};
    c.qty = qty;
    c.tif = tif;
    return c;
}

// A two-sided book with `n` resting orders, geometric depth around 100.00.
template <class Engine>
std::vector<std::pair<OrderId, Command>> populate(Engine& e, Rng& rng, std::size_t n) {
    std::vector<std::pair<OrderId, Command>> live;
    for (std::size_t i = 0; i < n; ++i) {
        const Side side = i % 2 == 0 ? Side::Buy : Side::Sell;
        const auto off = static_cast<std::int32_t>(1 + rng.geometric(4, 200)) * 100;
        const Command c =
            new_cmd(0, side, side == Side::Buy ? 1'000'000 - off : 1'000'000 + off, 100);
        LastOrder s;
        e.process(c, s);
        live.emplace_back(s.id, c);
    }
    return live;
}

struct OpResult {
    std::vector<double> ns_per_op;       // one per repetition
    std::vector<std::uint32_t> batches;  // ticks per batch of kBatch, all repetitions
    std::uint64_t allocations{0};
    std::uint64_t ops{0};
};

// Times batches of kBatch operations. `prepare` runs untimed before each batch, `restore` after.
template <class Prepare, class Op, class Restore>
OpResult run_op(int reps, std::size_t batches, Prepare&& prepare, Op&& op, Restore&& restore) {
    OpResult out;
    out.batches.reserve(batches * static_cast<std::size_t>(reps));
    for (int r = -1; r < reps; ++r) {  // repetition -1 is warmup
        std::uint64_t total = 0;
        for (std::size_t b = 0; b < batches; ++b) {
            prepare();
            const std::uint64_t a0 = test::allocations();
            const std::uint64_t t0 = ticks();
            for (std::size_t k = 0; k < kBatch; ++k) op(k);
            const std::uint64_t dt = ticks() - t0;
            const std::uint64_t allocs = test::allocations() - a0;
            restore();
            if (r < 0) continue;
            total += dt;
            out.batches.push_back(static_cast<std::uint32_t>(dt));
            out.allocations += allocs;
            out.ops += kBatch;
        }
        if (r >= 0) {
            out.ns_per_op.push_back(static_cast<double>(total) * ns_per_tick() /
                                    static_cast<double>(batches * kBatch));
        }
    }
    return out;
}

void emit(Report& rep, const char* name, const char* variant, OpResult r) {
    Row row("engine", name, variant);
    row.spread("ns_per_op", r.ns_per_op);
    row.latency("batch_", percentiles(r.batches, kBatch));
    row.num("allocs_per_op", static_cast<double>(r.allocations) / static_cast<double>(r.ops));
    rep.add(row);
}

template <class Engine>
void micro(Report& rep, const char* variant) {
    const Options& o = rep.options();
    const std::size_t batches = o.quick ? 1'000 : 8'000;
    constexpr std::size_t kResting = 20'000;
    const EngineConfig cfg = config(1, 4);
    CheapSink sink;

    {
        Engine e(cfg);
        Rng rng(1);
        auto live = populate(e, rng, kResting);
        std::vector<Command> cmds(kBatch);
        std::vector<OrderId> added(kBatch);
        const auto res = run_op(
            o.repetitions, batches,
            [&] {
                for (auto& c : cmds) {
                    c = live[rng.below(kResting)].second;
                }
            },
            [&](std::size_t k) {
                LastOrder s;
                e.process(cmds[k], s);
                added[k] = s.id;
            },
            [&] {
                for (const OrderId id : added) {
                    Command c;
                    c.kind = CommandKind::Cancel;
                    c.order = id;
                    e.process(c, sink);
                }
            });
        emit(rep, "insert (passive)", variant, res);
    }
    {
        Engine e(cfg);
        Rng rng(2);
        auto live = populate(e, rng, kResting);
        std::vector<std::size_t> pick(kBatch);
        std::vector<Command> cmds(kBatch);
        std::size_t stride = 0;
        const auto res = run_op(
            o.repetitions, batches,
            [&] {
                for (std::size_t k = 0; k < kBatch; ++k) {
                    stride = (stride + 1 + rng.below(1'000)) % kResting;
                    // distinct picks: redraw on collision
                    while (std::find(pick.begin(), pick.begin() + static_cast<long>(k), stride) !=
                           pick.begin() + static_cast<long>(k)) {
                        stride = (stride + 1) % kResting;
                    }
                    pick[k] = stride;
                    cmds[k] = Command{};
                    cmds[k].kind = CommandKind::Cancel;
                    cmds[k].order = live[stride].first;
                }
            },
            [&](std::size_t k) { e.process(cmds[k], sink); },
            [&] {
                for (const std::size_t i : pick) {
                    LastOrder s;
                    e.process(live[i].second, s);
                    live[i].first = s.id;
                }
            });
        emit(rep, "cancel (random)", variant, res);
    }
    {
        Engine e(cfg);
        Rng rng(3);
        auto live = populate(e, rng, kResting);
        std::vector<Command> cmds(kBatch);
        const auto res = run_op(
            o.repetitions, batches,
            [&] {
                for (auto& c : cmds) {
                    auto& [id, orig] = live[rng.below(kResting)];
                    c = Command{};
                    c.kind = CommandKind::Replace;
                    c.order = id;
                    const std::int32_t step = (1 + static_cast<std::int32_t>(rng.below(3))) * 100;
                    const std::int32_t away = orig.side == Side::Buy ? -step : step;
                    c.price = Price{orig.price.v + away};
                    c.qty = 100;
                }
            },
            [&](std::size_t k) { e.process(cmds[k], sink); }, [] {});
        emit(rep, "replace (moves price)", variant, res);
    }
    for (const std::uint32_t makers : {1U, 8U}) {
        Engine e(cfg);
        Rng rng(4);
        populate(e, rng, kResting);
        const Command maker = new_cmd(0, Side::Sell, 1'000'000, 10);
        const Command taker = new_cmd(1, Side::Buy, 1'000'000, 10 * makers, Tif::Ioc);
        const auto res = run_op(
            o.repetitions, makers == 1 ? batches : batches / 4,
            [&] {
                for (std::size_t k = 0; k < kBatch * makers; ++k) e.process(maker, sink);
            },
            [&](std::size_t) { e.process(taker, sink); }, [] {});
        emit(rep, makers == 1 ? "match (1 fill)" : "match (8 fills)", variant, res);
    }
    keep(sink.acc);
}

template <class Engine>
void mixed(Report& rep, const char* variant, const std::vector<Command>& cmds,
           const EngineConfig& cfg) {
    const Options& o = rep.options();
    std::vector<double> rate;
    std::vector<std::uint32_t> single;
    single.reserve(cmds.size() * static_cast<std::size_t>(o.repetitions));
    std::uint64_t allocs = 0;
    for (int r = -1; r < o.repetitions; ++r) {
        {  // throughput pass, no clock inside the loop
            Engine e(cfg);
            CheapSink sink;
            const std::uint64_t a0 = test::allocations();
            const std::uint64_t t0 = ticks();
            for (const Command& c : cmds) e.process(c, sink);
            const double s = static_cast<double>(ticks() - t0) * ns_per_tick() * 1e-9;
            allocs = test::allocations() - a0;
            if (r >= 0) rate.push_back(static_cast<double>(cmds.size()) / s / 1e6);
            keep(sink.acc);
        }
        {  // latency pass, every command timed
            Engine e(cfg);
            CheapSink sink;
            std::uint64_t t0 = ticks();
            for (const Command& c : cmds) {
                e.process(c, sink);
                const std::uint64_t t1 = ticks();
                if (r >= 0) single.push_back(static_cast<std::uint32_t>(t1 - t0));
                t0 = t1;
            }
            keep(sink.acc);
        }
    }
    Row row("engine", "mixed workload", variant);
    row.spread("mops", rate);
    row.latency("op_", percentiles(single));
    row.num("allocs_per_op", static_cast<double>(allocs) / static_cast<double>(cmds.size()));
    row.num("commands", static_cast<double>(cmds.size()));
    rep.add(row);
}

}  // namespace

void bench_engine(Report& rep) {
    micro<ReferenceEngine>(rep, "std::map reference");
    micro<FlatEngine>(rep, "flat");

    // Record one command stream, then play exactly the same bytes through both engines.
    const EngineConfig cfg = config(8, 32);
    sim::WorkloadConfig wc;
    wc.symbols = 8;
    wc.clients = 32;
    wc.target_open = 5'000;
    const std::size_t n = rep.options().quick ? 200'000 : 1'000'000;
    std::vector<Command> cmds;
    cmds.reserve(n);
    {
        FlatEngine e(cfg);
        sim::Workload w(wc);
        for (std::size_t i = 0; i < n; ++i) {
            cmds.push_back(w.next());
            e.process(cmds.back(), w);
        }
    }
    mixed<ReferenceEngine>(rep, "std::map reference", cmds, cfg);
    mixed<FlatEngine>(rep, "flat", cmds, cfg);
}

}  // namespace titan::bench
