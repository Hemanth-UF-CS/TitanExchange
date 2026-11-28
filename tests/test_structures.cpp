#include <doctest/doctest.h>

#include <map>
#include <set>
#include <unordered_map>

#include "titan/core/rng.hpp"
#include "titan/orderbook/level_bitmap.hpp"
#include "titan/orderbook/order_index.hpp"
#include "titan/orderbook/order_pool.hpp"
#include "titan/orderbook/price_ladder.hpp"

using namespace titan;

TEST_CASE("pool hands out every slot once and reuses released ones") {
    OrderPool pool(100);
    std::set<Slot> seen;
    for (int i = 0; i < 100; ++i) seen.insert(pool.acquire());
    CHECK(seen.size() == 100);
    CHECK(pool.acquire() == kNil);
    pool.release(42);
    CHECK(pool.in_use() == 99);
    CHECK(pool.acquire() == 42);
}

TEST_CASE_TEMPLATE("index agrees with unordered_map", Hash, IdentityHash, FibonacciHash, BlockHash,
                   SpacedHash) {
    for (const std::uint64_t seed : {1, 2, 3}) {
        Rng rng(seed);
        BasicOrderIndex<Hash> index(512);
        std::unordered_map<std::uint64_t, Slot> model;
        for (int i = 0; i < 200'000; ++i) {
            // Small key space with a stride forces long probe runs and wraparound.
            const std::uint64_t key =
                rng.below(700) * (seed == 3 ? 64 : 1) + (seed == 2 ? ~1000ULL : 0);
            const OrderId id{key};
            if (rng.chance(50)) {
                if (model.size() < 512) {
                    const Slot slot = rng.below(1000);
                    CHECK(index.insert(id, slot) == model.emplace(key, slot).second);
                }
            } else {
                CHECK(index.erase(id) == (model.erase(key) == 1));
            }
            const auto it = model.find(key);
            CHECK(index.find(id) == (it == model.end() ? kNil : it->second));
            CHECK(index.size() == model.size());
        }
        for (const auto& [k, v] : model) CHECK(index.find(OrderId{k}) == v);
        CHECK(index.valid());
    }
}

TEST_CASE_TEMPLATE("index keeps Robin Hood order at full load", Hash, IdentityHash, FibonacciHash,
                   BlockHash, SpacedHash) {
    Rng rng(11);
    BasicOrderIndex<Hash> index(504);  // table of 1024, so 504 entries is the 50% limit
    std::vector<std::uint64_t> live;
    for (int i = 0; i < 40'000; ++i) {
        if (live.size() < 504 && (live.size() < 480 || rng.chance(50))) {
            const std::uint64_t key = rng.next();
            REQUIRE(index.insert(OrderId{key}, 1));
            live.push_back(key);
        } else {
            const std::size_t k = rng.below(static_cast<std::uint32_t>(live.size()));
            REQUIRE(index.erase(OrderId{live[k]}));
            live[k] = live.back();
            live.pop_back();
        }
        if (i % 50 == 0) REQUIRE(index.valid());
    }
}

TEST_CASE("index: fresh ids landing on a block of old ones stay near home") {
    // 20k long-lived orders, then short-lived ones whose ids wrap around the table many times.
    BasicOrderIndex<SpacedHash> index(1U << 18);
    for (std::uint64_t id = 1; id <= 20'000; ++id) index.insert(OrderId{id}, 1);
    std::uint64_t worst = 0;
    std::uint64_t id = 20'001;
    for (int round = 0; round < 8; ++round) {
        id += (1ULL << 18) - 20'000;  // jump to where the next epoch meets the old block
        for (int burst = 0; burst < 40; ++burst) {
            for (int k = 0; k < 256; ++k) index.insert(OrderId{id + static_cast<unsigned>(k)}, 2);
            worst = std::max(worst, burst % 10 == 0 ? index.max_displacement() : 0);
            for (int k = 0; k < 256; ++k) index.erase(OrderId{id + static_cast<unsigned>(k)});
            id += 256;
        }
    }
    CHECK(index.size() == 20'000);
    CHECK(worst <= 4);
}

TEST_CASE("bitmap agrees with std::set at every supported size") {
    for (const std::uint32_t bits : {64U, 4096U, 8192U, 262144U}) {
        Rng rng(bits);
        LevelBitmap bm(bits);
        std::set<std::uint32_t> model;
        CHECK(bm.highest() == LevelBitmap::kNone);
        for (int i = 0; i < 20'000; ++i) {
            const std::uint32_t x = rng.below(bits);
            if (rng.chance(model.size() > 200 ? 70 : 30)) {
                // remove something that exists half the time
                const auto it = model.lower_bound(x);
                const std::uint32_t y = it == model.end() ? x : *it;
                bm.clear(y);
                model.erase(y);
            } else {
                bm.set(x);
                model.insert(x);
            }
            CHECK(bm.highest() ==
                  (model.empty() ? -1 : static_cast<std::int32_t>(*model.rbegin())));
            auto it = model.lower_bound(x);
            const std::int32_t want =
                it == model.begin() ? -1 : static_cast<std::int32_t>(*std::prev(it));
            CHECK(bm.below(x) == want);
            CHECK(bm.empty() == model.empty());
        }
    }
}

TEST_CASE("ladder agrees with std::map while the price wanders") {
    for (const Side side : {Side::Buy, Side::Sell}) {
        for (const std::int32_t tick : {1, 5, 100}) {
            Rng rng(static_cast<std::uint64_t>(tick));
            PriceLadder ladder(side, {tick, 64, 16});
            std::map<std::int32_t, std::uint32_t> model;
            std::int32_t mid = 1'000'000;
            for (int i = 0; i < 60'000; ++i) {
                mid += static_cast<std::int32_t>(rng.range(-2, 2)) * tick;
                std::int32_t px = mid + static_cast<std::int32_t>(rng.range(-60, 60)) * tick;
                if (rng.chance(5)) px += static_cast<std::int32_t>(rng.range(0, tick));  // off grid
                if (rng.chance(1)) px = 1 + static_cast<std::int32_t>(rng.below(kMaxPrice));
                if (rng.chance(55) && model.size() < 120) {
                    Level& l = ladder.find_or_create(Price{px});
                    ++l.orders;
                    ++model[px];
                    CHECK(l.orders == model[px]);
                } else if (!model.empty()) {
                    auto it = model.lower_bound(px);
                    if (it == model.end()) --it;
                    Level* l = ladder.find(Price{it->first});
                    REQUIRE(l != nullptr);
                    REQUIRE(l->orders == it->second);
                    if (--l->orders == 0) {
                        ladder.remove(Price{it->first});
                        model.erase(it);
                    } else {
                        --it->second;
                    }
                }
                REQUIRE(ladder.empty() == model.empty());
                REQUIRE(ladder.level_count() == model.size());
                if (!model.empty()) {
                    const std::int32_t best =
                        side == Side::Buy ? model.rbegin()->first : model.begin()->first;
                    REQUIRE(ladder.best_price() == Price{best});
                    REQUIRE(ladder.best()->orders == model[best]);
                }
                if (i % 64 == 0) {
                    REQUIRE(ladder.valid());
                    std::vector<std::int32_t> got;
                    ladder.for_each([&](Price p, const Level&) {
                        got.push_back(p.v);
                        return true;
                    });
                    std::vector<std::int32_t> want;
                    for (const auto& [p, n] : model) want.push_back(p);
                    if (side == Side::Buy) std::reverse(want.begin(), want.end());
                    REQUIRE(got == want);
                }
            }
            CHECK(ladder.rebases() > 0);
        }
    }
}

TEST_CASE("off-grid prices do not trigger re-centring") {
    PriceLadder ladder(Side::Buy, {100, 64, 16});
    for (int i = 0; i < 1000; ++i) ladder.find_or_create(Price{10'001 + i * 100}).orders = 1;
    CHECK(ladder.rebases() == 0);
    CHECK(ladder.sparse_count() == 1000);
    CHECK(ladder.best_price() == Price{10'001 + 999 * 100});
}

TEST_CASE("on-grid prices near the touch are dense, whatever the starting price") {
    // Correctness does not depend on this, speed does: a mis-anchored window would quietly push
    // every level through the sorted fallback.
    for (const Side side : {Side::Buy, Side::Sell}) {
        for (const std::int32_t start : {100, 12'300, 1'000'000, kMaxPrice - 100'000}) {
            PriceLadder ladder(side, {100, 256, 16});
            const std::int32_t away = side == Side::Buy ? -100 : 100;
            for (int i = 0; i < 150 && start + i * away > 0; ++i) {
                ladder.find_or_create(Price{start + i * away}).orders = 1;
            }
            CHECK(ladder.sparse_count() == 0);
            CHECK(ladder.valid());
        }
    }
}

TEST_CASE("window follows a drifting touch") {
    PriceLadder ladder(Side::Buy, {100, 256, 16});
    for (int i = 0; i < 100'000; ++i) {
        ladder.find_or_create(Price{1'000'000 + i * 100}).orders = 1;
        if (i >= 50) {
            Level* old = ladder.find(Price{1'000'000 + (i - 50) * 100});
            old->orders = 0;
            ladder.remove(Price{1'000'000 + (i - 50) * 100});
        }
        REQUIRE(ladder.sparse_count() <= 64);
    }
    CHECK(ladder.rebases() < 100'000 / 32);
    CHECK(ladder.valid());
}
