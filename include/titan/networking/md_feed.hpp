#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "titan/core/hash.hpp"
#include "titan/core/rng.hpp"
#include "titan/networking/md_protocol.hpp"
#include "titan/orderbook/flat_book.hpp"

namespace titan::net {

// Books rebuilt purely from market data. Used by the publisher to serve snapshots and by
// subscribers as the product.
class MdBooks {
  public:
    MdBooks(std::uint32_t symbols, std::uint32_t max_orders);
    // False if the message does not make sense against the current book.
    [[nodiscard]] bool apply(const MdMessage& m);
    void clear();
    [[nodiscard]] std::vector<MdMessage> snapshot() const;
    [[nodiscard]] std::uint64_t hash() const;
    [[nodiscard]] const FlatBook& book(SymbolId s) const { return books_[raw(s)]; }
    [[nodiscard]] std::uint32_t orders() const noexcept { return storage_->pool.in_use(); }

  private:
    std::uint32_t symbols_;
    std::uint32_t max_orders_;
    std::unique_ptr<BookStorage> storage_;
    std::vector<FlatBook> books_;
};

// The same digest MdBooks::hash() computes, taken from an engine's books.
template <class Engine>
std::uint64_t visible_hash(const Engine& e) {
    StateHash h;
    for (std::size_t s = 0; s < e.symbols(); ++s) {
        for (const Side side : {Side::Buy, Side::Sell}) {
            h.add(std::uint64_t{0xb00c});
            e.book(SymbolId(s)).for_each(side, [&](const RestingOrder& o) {
                h.add(o.id);
                h.add(o.price.v);
                h.add(o.qty);
            });
        }
    }
    return h.value();
}

// Sequencing, packetizing, history and snapshots. No sockets: callers move the bytes.
class MdPublisher {
  public:
    MdPublisher(std::uint64_t session, std::uint32_t symbols, std::uint32_t max_orders,
                std::size_t history);

    // Seeds the mirror after recovery, before the first publish.
    void seed(std::span<const MdMessage> orders);
    // Queues an event for the current packet. Call flush when the burst ends.
    void publish(const Event& e);
    [[nodiscard]] bool packet_ready() const noexcept { return pending_ == kMaxPerPacket; }
    // Current packet, or empty if nothing is pending. Valid until the next publish.
    std::span<const std::byte> flush();
    std::span<const std::byte> heartbeat();
    [[nodiscard]] RecoveryReply answer(const RecoveryRequest& r) const;
    [[nodiscard]] SeqNo next_seq() const noexcept { return next_; }
    [[nodiscard]] const MdBooks& books() const noexcept { return books_; }

  private:
    std::uint64_t session_;
    SeqNo next_{1};
    MdBooks books_;
    std::vector<MdMessage> history_;  // ring indexed by seq
    std::vector<std::byte> packet_;
    std::size_t pending_{0};
};

// Subscriber state machine: dedup, reorder, gap detection, recovery. No sockets here either, which
// is what lets the tests drive it through thousands of loss patterns deterministically.
class FeedClient {
  public:
    struct Config {
        std::uint32_t symbols{1};
        std::uint32_t max_orders{1U << 16};
        std::size_t max_buffered{1U << 14};  // out-of-order messages held before giving up
        std::uint32_t reorder_grace{2};      // packets to wait before calling a gap a loss
    };
    enum class State : std::uint8_t { NeedSnapshot, Live, Gap };

    explicit FeedClient(const Config& cfg);

    void on_packet(std::span<const std::byte> packet);
    void on_reply(const RecoveryReply& r);
    // What to ask the recovery service for, if anything. Each request is returned once; call
    // retry() when one was lost or timed out.
    std::optional<RecoveryRequest> take_request();
    void retry() noexcept { requested_ = false; }

    struct Stats {
        std::uint64_t applied{0};
        std::uint64_t duplicates{0};
        std::uint64_t buffered{0};
        std::uint64_t gaps{0};
        std::uint64_t retransmits{0};
        std::uint64_t snapshots{0};
        std::uint64_t malformed{0};
        std::uint64_t inconsistent{0};  // message did not fit the book; forces a snapshot
    };
    [[nodiscard]] State state() const noexcept { return state_; }
    [[nodiscard]] SeqNo next_seq() const noexcept { return next_; }
    [[nodiscard]] const Stats& stats() const noexcept { return stats_; }
    [[nodiscard]] const MdBooks& books() const noexcept { return books_; }

  private:
    void offer(SeqNo seq, const MdMessage& m);
    void drain();
    void need_snapshot();
    void note_gap();

    Config cfg_;
    State state_{State::NeedSnapshot};
    std::uint64_t session_{0};
    SeqNo next_{0};
    SeqNo announced_{0};  // highest sequence known to exist, plus one
    std::map<SeqNo, MdMessage> pending_;
    MdBooks books_;
    bool requested_{false};
    std::uint32_t gap_age_{0};
    Stats stats_;
};

// Seeded network that drops, duplicates and delays packets.
class LossyLink {
  public:
    struct Config {
        std::uint64_t seed{1};
        std::uint32_t drop_pct{0};
        std::uint32_t dup_pct{0};
        std::uint32_t delay_pct{0};  // held back...
        std::uint32_t max_delay{8};  // ...for up to this many later packets
    };
    explicit LossyLink(const Config& cfg) : cfg_(cfg), rng_(cfg.seed) {}

    template <class F>
    void send(std::span<const std::byte> p, F&& deliver) {
        ++clock_;
        if (!rng_.chance(cfg_.drop_pct)) {
            const int copies = rng_.chance(cfg_.dup_pct) ? 2 : 1;
            for (int i = 0; i < copies; ++i) {
                if (rng_.chance(cfg_.delay_pct)) {
                    held_.emplace(clock_ + 1 + rng_.below(cfg_.max_delay),
                                  std::vector<std::byte>(p.begin(), p.end()));
                } else {
                    deliver(p);
                }
            }
        }
        while (!held_.empty() && held_.begin()->first <= clock_) {
            deliver(std::span<const std::byte>(held_.begin()->second));
            held_.erase(held_.begin());
        }
    }

  private:
    Config cfg_;
    Rng rng_;
    std::uint64_t clock_{0};
    std::multimap<std::uint64_t, std::vector<std::byte>> held_;
};

}  // namespace titan::net
