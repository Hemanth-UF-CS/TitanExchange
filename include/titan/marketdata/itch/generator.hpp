#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <vector>

#include "titan/core/rng.hpp"
#include "titan/marketdata/itch/codec.hpp"

namespace titan::itch {

struct GeneratorConfig {
    std::uint64_t seed{42};
    std::uint64_t messages{200'000};  // approximate, excluding the opening and closing spin
    std::uint16_t symbols{16};
    std::uint32_t target_open{400};  // resting orders per symbol
    std::uint64_t first_ref{1};
};

// Emits a self-consistent synthetic trading day covering all 23 message types: directory spin,
// order flow that never crosses the displayed book, halts, crosses, end of day. Output is a pure
// function of the configuration.
class Generator {
  public:
    explicit Generator(const GeneratorConfig& cfg);

    // Appends framed (length-prefixed) messages to `out`. False once the day is over.
    bool step(std::vector<std::byte>& out);
    [[nodiscard]] std::uint64_t emitted() const noexcept { return emitted_; }

  private:
    struct Live {
        OrderRef ref;
        std::uint32_t shares;
        std::uint32_t price;
        char side;
    };
    struct Sym {
        Stock stock{};
        std::uint32_t mid{};
        std::uint32_t tick{};
        std::vector<Live> live;
        std::map<std::uint32_t, std::deque<OrderRef>> bids, asks;  // FIFO per price
    };

    template <class M>
    void emit(std::vector<std::byte>& out, M m, std::uint16_t locate);
    void opening(std::vector<std::byte>& out);
    void closing(std::vector<std::byte>& out);
    void flow(std::vector<std::byte>& out);
    void rare(std::vector<std::byte>& out, std::uint16_t locate);
    void add(std::vector<std::byte>& out, std::uint16_t locate);
    void take(std::vector<std::byte>& out, std::uint16_t locate);
    void shrink(std::vector<std::byte>& out, std::uint16_t locate);
    void erase(Sym& s, std::size_t i);
    std::uint32_t passive_price(Sym& s, char side);
    OrderRef next_ref() { return ref_ += 1 + rng_.geometric(1, 8); }

    GeneratorConfig cfg_;
    Rng rng_;
    std::vector<Sym> syms_;  // index 0 unused, locate codes start at 1
    std::uint64_t now_{4ULL * 3600 * 1'000'000'000};
    std::uint64_t emitted_{0};
    OrderRef ref_;
    std::uint64_t match_{0};
    std::uint16_t tracking_{0};
    int phase_{0};
};

}  // namespace titan::itch
