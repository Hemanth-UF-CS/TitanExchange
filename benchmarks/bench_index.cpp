// Order-id index in isolation, on the id streams the two use cases really produce.
#include <unordered_map>

#include "harness.hpp"
#include "titan/core/rng.hpp"
#include "titan/orderbook/order_index.hpp"

namespace titan::bench {

namespace {

struct Op {
    std::uint64_t key;
    std::uint8_t kind;  // 0 insert, 1 find, 2 erase
};

enum class Keys { Sequential, Gapped, Strided };

// Add/lookup/delete mix over a window of live ids, skewed towards recent ones.
std::vector<Op> trace(Keys keys, std::size_t ops, std::size_t live_target) {
    Rng rng(7);
    std::vector<Op> out;
    std::vector<std::uint64_t> live;
    std::uint64_t id = 1'000'000;
    out.reserve(ops);
    while (out.size() < ops) {
        if (live.size() < live_target || rng.chance(45)) {
            switch (keys) {
                case Keys::Sequential:
                    ++id;
                    break;
                case Keys::Gapped:
                    id += 1 + rng.geometric(1, 12);
                    break;
                case Keys::Strided:
                    id += 1ULL << 20;
                    break;  // hostile to identity hashing
            }
            live.push_back(id);
            out.push_back({id, 0});
        } else {
            const auto n = static_cast<std::uint32_t>(live.size());
            const std::uint32_t back = std::min(rng.geometric(6, 1U << 20), n - 1);
            const std::size_t i = rng.chance(60) ? n - 1 - back : rng.below(n);
            if (rng.chance(30)) {
                out.push_back({live[i], 1});
            } else {
                out.push_back({live[i], 2});
                live[i] = live.back();
                live.pop_back();
            }
        }
    }
    return out;
}

struct StdMap {
    explicit StdMap(std::uint32_t n) { m.reserve(n); }
    void insert(OrderId id, Slot s) { m.emplace(raw(id), s); }
    Slot find(OrderId id) const {
        const auto it = m.find(raw(id));
        return it == m.end() ? kNil : it->second;
    }
    void erase(OrderId id) { m.erase(raw(id)); }
    std::unordered_map<std::uint64_t, Slot> m;
};

template <class Index>
void run(Report& rep, const char* stream, const char* variant, const std::vector<Op>& ops,
         std::uint32_t cap, std::size_t limit) {
    std::vector<double> ns;
    const std::size_t n = std::min(limit, ops.size());
    for (int r = -1; r < rep.options().repetitions; ++r) {
        Index index(cap);
        std::uint64_t acc = 0;
        const std::uint64_t t0 = ticks();
        for (std::size_t i = 0; i < n; ++i) {
            const Op& op = ops[i];
            switch (op.kind) {
                case 0:
                    index.insert(OrderId{op.key}, static_cast<Slot>(op.key & 0xffffff));
                    break;
                case 1:
                    acc += index.find(OrderId{op.key});
                    break;
                default:
                    index.erase(OrderId{op.key});
                    break;
            }
        }
        const std::uint64_t dt = ticks() - t0;
        keep(acc);
        if (r >= 0) ns.push_back(static_cast<double>(dt) * ns_per_tick() / static_cast<double>(n));
    }
    rep.add(Row("index", stream, variant).spread("ns_per_op", ns));
}

// Bursts of short-lived ids passing over a block of 20k long-lived ones, as after an opening burst.
std::vector<Op> overlap_trace(std::uint32_t cap, std::size_t ops) {
    std::vector<Op> out;
    for (std::uint64_t id = 1; id <= 20'000; ++id) out.push_back({id, 0});
    std::uint64_t id = cap + 1;
    while (out.size() < ops) {
        for (unsigned k = 0; k < 256; ++k) out.push_back({id + k, 0});
        for (unsigned k = 0; k < 256; ++k) out.push_back({id + k, 2});
        id += 256;
        if (id % cap > 20'000) id += cap - 20'000;
    }
    return out;
}

}  // namespace

void bench_index(Report& rep) {
    const std::size_t ops = rep.options().quick ? 300'000 : 2'000'000;
    const std::uint32_t cap = 1U << 18;
    const struct {
        Keys k;
        const char* name;
    } streams[] = {{Keys::Sequential, "sequential ids"},
                   {Keys::Gapped, "increasing ids with gaps"},
                   {Keys::Strided, "ids 2^20 apart"}};
    for (const auto& s : streams) {
        const auto t = trace(s.k, ops, 100'000);
        // Identity hashing degenerates to a linear scan on the strided stream, and libc++'s
        // unordered_map does the same because std::hash is the identity and the bucket count a
        // power of two. A short prefix is enough to show it.
        const std::size_t limit = s.k == Keys::Strided ? 5'000 : ops;
        run<StdMap>(rep, s.name, "std::unordered_map", t, cap, limit);
        run<BasicOrderIndex<FibonacciHash>>(rep, s.name, "open addressing, fibonacci", t, cap, ops);
        run<BasicOrderIndex<SpacedHash>>(rep, s.name, "open addressing, spaced", t, cap, ops);
        run<BasicOrderIndex<BlockHash>>(rep, s.name, "open addressing, blocked", t, cap, ops);
        run<BasicOrderIndex<IdentityHash>>(rep, s.name, "open addressing, identity", t, cap, limit);
    }
    const auto t = overlap_trace(cap, ops / 4);
    const char* name = "bursts over old block";
    run<StdMap>(rep, name, "std::unordered_map", t, cap, t.size());
    run<BasicOrderIndex<FibonacciHash>>(rep, name, "open addressing, fibonacci", t, cap, t.size());
    run<BasicOrderIndex<SpacedHash>>(rep, name, "open addressing, spaced", t, cap, t.size());
    run<BasicOrderIndex<BlockHash>>(rep, name, "open addressing, blocked", t, cap, t.size());
    run<BasicOrderIndex<IdentityHash>>(rep, name, "open addressing, identity", t, cap, t.size());
}

}  // namespace titan::bench
