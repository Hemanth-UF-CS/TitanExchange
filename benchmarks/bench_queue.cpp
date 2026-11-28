#include <thread>

#include "harness.hpp"
#include "titan/matching/command.hpp"
#include "titan/messaging/baseline_queues.hpp"
#include "titan/messaging/spsc_ring.hpp"

namespace titan::bench {

namespace {

constexpr std::size_t kCapacity = 1024;

// One-way throughput with a 48-byte payload, both threads spinning.
template <class Q>
void stream(Report& rep, const char* variant) {
    const std::uint64_t n = rep.options().quick ? 1'000'000 : 5'000'000;
    std::vector<double> rate;
    for (int r = -1; r < rep.options().repetitions; ++r) {
        Q q(kCapacity);
        std::thread producer([&] {
            prefer_performance_core();
            Command c;
            for (std::uint64_t i = 0; i < n; ++i) {
                c.token = i;
                while (!q.try_push(c)) cpu_relax();
            }
        });
        std::uint64_t acc = 0;
        const std::uint64_t t0 = ticks();
        for (std::uint64_t i = 0; i < n; ++i) {
            Command c;
            while (!q.try_pop(c)) cpu_relax();
            acc += c.token;
        }
        const double s = static_cast<double>(ticks() - t0) * ns_per_tick() * 1e-9;
        producer.join();
        keep(acc);
        if (r >= 0) rate.push_back(static_cast<double>(n) / s / 1e6);
    }
    rep.add(Row("queue", "stream, 48-byte items", variant).spread("mops", rate));
}

void stream_batched(Report& rep) {
    const std::uint64_t n = rep.options().quick ? 1'000'000 : 10'000'000;
    std::vector<double> rate;
    for (int r = -1; r < rep.options().repetitions; ++r) {
        SpscRing<Command> q(kCapacity);
        std::thread producer([&] {
            prefer_performance_core();
            std::vector<Command> buf(32);
            std::uint64_t i = 0;
            while (i < n) {
                for (auto& c : buf) c.token = i++;
                std::span<const Command> rest(buf);
                while (!rest.empty()) {
                    const std::size_t took = q.push_batch(rest);
                    rest = rest.subspan(took);
                    if (took == 0) cpu_relax();
                }
            }
        });
        std::vector<Command> buf(32);
        std::uint64_t acc = 0;
        std::uint64_t got = 0;
        const std::uint64_t total = (n + 31) / 32 * 32;
        const std::uint64_t t0 = ticks();
        while (got < total) {
            const std::size_t k = q.pop_batch(buf);
            for (std::size_t j = 0; j < k; ++j) acc += buf[j].token;
            got += k;
            if (k == 0) cpu_relax();
        }
        const double s = static_cast<double>(ticks() - t0) * ns_per_tick() * 1e-9;
        producer.join();
        keep(acc);
        if (r >= 0) rate.push_back(static_cast<double>(total) / s / 1e6);
    }
    rep.add(Row("queue", "stream, 48-byte items", "SpscRing, batches of 32").spread("mops", rate));
}

// Ping-pong through two queues. Half the round trip is the one-way hand-off.
template <class Q>
void ping_pong(Report& rep, const char* variant) {
    const std::size_t n = rep.options().quick ? 100'000 : 500'000;
    std::vector<std::uint32_t> rtt;
    rtt.reserve(n);
    Q there(kCapacity);
    Q back(kCapacity);
    std::thread echo([&] {
        prefer_performance_core();
        for (std::size_t i = 0; i < n + 1'000; ++i) {
            Command c;
            while (!there.try_pop(c)) cpu_relax();
            while (!back.try_push(c)) cpu_relax();
        }
    });
    Command c;
    for (std::size_t i = 0; i < n + 1'000; ++i) {
        const std::uint64_t t0 = ticks();
        while (!there.try_push(c)) cpu_relax();
        while (!back.try_pop(c)) cpu_relax();
        if (i >= 1'000) rtt.push_back(static_cast<std::uint32_t>(ticks() - t0));
    }
    echo.join();
    rep.add(Row("queue", "ping-pong round trip", variant).latency("rtt_", percentiles(rtt)));
}

}  // namespace

void bench_queue(Report& rep) {
    stream<MutexQueue<Command>>(rep, "mutex");
    stream<NaiveSpsc<Command>>(rep, "naive atomics (seq_cst, shared line)");
    stream<PaddedSpsc<Command>>(rep, "acquire/release, padded");
    stream<SpscRing<Command>>(rep, "SpscRing (padded, cached indices)");
    stream_batched(rep);
    ping_pong<MutexQueue<Command>>(rep, "mutex");
    ping_pong<NaiveSpsc<Command>>(rep, "naive atomics (seq_cst, shared line)");
    ping_pong<PaddedSpsc<Command>>(rep, "acquire/release, padded");
    ping_pong<SpscRing<Command>>(rep, "SpscRing (padded, cached indices)");
}

}  // namespace titan::bench
