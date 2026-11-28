#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "titan/core/rng.hpp"
#include "titan/matching/command.hpp"
#include "titan/matching/event.hpp"

namespace titan::sim {

struct WorkloadConfig {
    std::uint64_t seed{1};
    std::uint32_t symbols{4};
    std::uint32_t clients{8};
    std::int32_t tick{100};
    std::int32_t start_price{1'000'000};
    std::uint32_t target_open{2'000};  // per symbol; above it cancels outnumber adds
    std::uint32_t pct_aggressive{8};   // of new orders, priced through the touch
    std::uint32_t pct_ioc{4};
    std::uint32_t pct_fok{2};
    std::uint32_t pct_market{2};
    std::uint32_t pct_replace{12};  // of all commands
    std::uint32_t pct_garbage{0};   // deliberately invalid commands
    std::uint32_t walk_every{64};   // commands between one-tick moves of the mid
    std::uint32_t pct_far{2};       // of new orders, priced far from the mid
};

// Produces an endless command stream. Feed the resulting events back through on_event so that
// cancels and replaces target orders that really exist. Same seed and same engine semantics give
// the same stream on every platform.
class Workload {
  public:
    explicit Workload(const WorkloadConfig& cfg);
    Command next();
    void on_event(const Event& e);
    [[nodiscard]] std::size_t live() const noexcept { return pos_.size(); }

  private:
    struct Live {
        OrderId id;
        ClientId client;
        Price price;
        Qty qty;
    };
    Command make_new(SymbolId s);
    Command make_garbage(SymbolId s);
    void drop(SymbolId s, OrderId id);

    WorkloadConfig cfg_;
    Rng rng_;
    std::uint64_t n_{0};
    std::vector<std::int32_t> mid_;
    std::vector<std::vector<Live>> live_;
    std::unordered_map<std::uint64_t, std::size_t> pos_;
};

}  // namespace titan::sim
