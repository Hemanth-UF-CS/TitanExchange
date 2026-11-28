#include <doctest/doctest.h>

#include <array>
#include <thread>
#include <vector>

#include "titan/core/rng.hpp"
#include "titan/messaging/baseline_queues.hpp"
#include "titan/messaging/spsc_ring.hpp"

using namespace titan;

TEST_CASE("capacity is exact and full/empty are reported") {
    SpscRing<int> q(5);
    CHECK(q.capacity() == 8);
    int v = 0;
    CHECK_FALSE(q.try_pop(v));
    for (int round = 0; round < 10; ++round) {
        for (int i = 0; i < 8; ++i) CHECK(q.try_push(i));
        CHECK_FALSE(q.try_push(99));
        CHECK(q.size_approx() == 8);
        for (int i = 0; i < 8; ++i) {
            CHECK(q.try_pop(v));
            CHECK(v == i);
        }
        CHECK_FALSE(q.try_pop(v));
    }
}

TEST_CASE("batches are partial when they have to be, and wrap") {
    SpscRing<int> q(8);
    std::vector<int> in{0, 1, 2, 3, 4, 5};
    std::array<int, 16> out{};
    for (int round = 0; round < 20; ++round) {
        CHECK(q.push_batch(in) == 6);
        CHECK(q.push_batch(in) == 2);
        CHECK(q.push_batch(in) == 0);
        CHECK(q.pop_batch(std::span(out).first(3)) == 3);
        CHECK(q.pop_batch(out) == 5);
        CHECK(out[3] == 0);  // second push wrapped in after the first
        CHECK(out[4] == 1);
        CHECK(q.pop_batch(out) == 0);
    }
}

TEST_CASE("counters have their own cache lines") {
    CHECK(alignof(SpscRing<int>) == kCacheLine);
    CHECK(sizeof(SpscRing<int>) == 3 * kCacheLine);
}

namespace {
// Payload larger than a word, with redundancy, so torn or stale reads are visible.
struct Msg {
    std::uint64_t seq;
    std::uint64_t mix[5];
    static Msg make(std::uint64_t s) { return {s, {s * 3, ~s, s ^ 0xabcdef, s << 7, s + 1}}; }
    [[nodiscard]] bool ok(std::uint64_t s) const {
        const Msg m = make(s);
        if (seq != s) return false;
        for (int i = 0; i < 5; ++i) {
            if (mix[i] != m.mix[i]) return false;
        }
        return true;
    }
};
}  // namespace

TEST_CASE("two-thread stress: order, completeness, no torn payloads") {
    for (const std::size_t cap : {2, 8, 1024}) {
        constexpr std::uint64_t kCount = 300'000;
        SpscRing<Msg> q(cap);
        std::thread producer([&] {
            for (std::uint64_t i = 0; i < kCount; ++i) {
                while (!q.try_push(Msg::make(i))) std::this_thread::yield();
            }
        });
        std::uint64_t bad = 0;
        for (std::uint64_t i = 0; i < kCount; ++i) {
            Msg m;
            while (!q.try_pop(m)) std::this_thread::yield();
            bad += !m.ok(i);
        }
        producer.join();
        CHECK(bad == 0);
        CHECK(q.size_approx() == 0);
    }
}

TEST_CASE("two-thread stress with random batch sizes") {
    constexpr std::uint64_t kCount = 300'000;
    SpscRing<Msg> q(64);
    std::thread producer([&] {
        Rng rng(1);
        std::vector<Msg> buf;
        std::uint64_t i = 0;
        while (i < kCount) {
            buf.clear();
            const std::uint64_t n = std::min<std::uint64_t>(1 + rng.below(100), kCount - i);
            for (std::uint64_t k = 0; k < n; ++k) buf.push_back(Msg::make(i + k));
            std::span<const Msg> rest(buf);
            while (!rest.empty()) {
                const std::size_t took = q.push_batch(rest);
                rest = rest.subspan(took);
                if (took == 0) std::this_thread::yield();
            }
            i += n;
        }
    });
    Rng rng(2);
    std::vector<Msg> out(100);
    std::uint64_t i = 0;
    std::uint64_t bad = 0;
    while (i < kCount) {
        const std::size_t n = q.pop_batch(std::span(out).first(1 + rng.below(100)));
        for (std::size_t k = 0; k < n; ++k) bad += !out[k].ok(i++);
        if (n == 0) std::this_thread::yield();
    }
    producer.join();
    CHECK(bad == 0);
}

TEST_CASE_TEMPLATE("baselines deliver in order too", Q, MutexQueue<Msg>, NaiveSpsc<Msg>,
                   PaddedSpsc<Msg>) {
    constexpr std::uint64_t kCount = 50'000;
    Q q(64);
    std::thread producer([&] {
        for (std::uint64_t i = 0; i < kCount; ++i) {
            while (!q.try_push(Msg::make(i))) std::this_thread::yield();
        }
    });
    std::uint64_t bad = 0;
    for (std::uint64_t i = 0; i < kCount; ++i) {
        Msg m;
        while (!q.try_pop(m)) std::this_thread::yield();
        bad += !m.ok(i);
    }
    producer.join();
    CHECK(bad == 0);
}
