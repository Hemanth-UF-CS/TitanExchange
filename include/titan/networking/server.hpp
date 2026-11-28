#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

#include "titan/matching/command_log.hpp"
#include "titan/matching/engine.hpp"

namespace titan::net {

struct ServerConfig {
    std::uint16_t order_port{0};  // 0 picks a free port
    std::uint16_t recovery_port{0};
    std::uint16_t md_port{0};  // UDP destination on loopback, 0 disables publication
    std::size_t inbound_capacity{1U << 14};
    std::size_t outbound_capacity{1U << 16};
    std::size_t md_capacity{1U << 16};
    std::size_t md_history{1U << 16};
    std::size_t max_send_buffer{1U << 20};  // per connection; beyond it the client is dropped
    std::size_t max_batch{64};              // commands per journal commit
    bool busy_poll{false};                  // spin instead of sleeping when idle
    std::uint32_t md_drop_every{0};         // test hook: skip every Nth UDP packet
};

struct ServerStats {
    std::atomic<std::uint64_t> commands{0};
    std::atomic<std::uint64_t> events{0};
    std::atomic<std::uint64_t> batches{0};
    std::atomic<std::uint64_t> inbound_full{0};     // gateway had to leave bytes unread
    std::atomic<std::uint64_t> outbound_stalls{0};  // engine waited for the gateway
    std::atomic<std::uint64_t> md_stalls{0};        // engine waited for the publisher
    std::atomic<std::uint64_t> slow_disconnects{0};
    std::atomic<std::uint64_t> protocol_disconnects{0};
    std::atomic<std::uint64_t> md_packets{0};
    std::atomic<std::uint64_t> md_send_failures{0};
};

// Three threads joined by SPSC rings:
//   gateway (TCP, sessions, framing) -> engine (sequencing, journal, matching) -> gateway
//                                              \-> publisher (UDP, history, TCP recovery)
// The gateway never blocks on the engine: a full inbound ring just stops it reading sockets, so
// TCP flow control reaches the client. The engine may wait for either consumer, and both of those
// always make progress, so there is no cycle.
class ExchangeServer {
  public:
    // `engine` may already hold recovered state. `log` may be null. Both must outlive the server.
    ExchangeServer(FlatEngine& engine, CommandLog* log, const ServerConfig& cfg);
    ~ExchangeServer();
    ExchangeServer(const ExchangeServer&) = delete;
    ExchangeServer& operator=(const ExchangeServer&) = delete;

    void start();
    // Drains nothing: stops the threads where they are. Safe to call twice.
    void stop();
    // Operator command (halt, kill switch). Any thread.
    void submit_admin(const Command& c);

    [[nodiscard]] std::uint16_t order_port() const;
    [[nodiscard]] std::uint16_t recovery_port() const;
    [[nodiscard]] const ServerStats& stats() const;
    // True once the journal failed. Order processing has stopped.
    [[nodiscard]] bool failed() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace titan::net
