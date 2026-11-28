#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "titan/networking/md_protocol.hpp"
#include "titan/networking/protocol.hpp"
#include "titan/networking/socket.hpp"

namespace titan::net {

// Minimal blocking order entry client.
class OrderClient {
  public:
    explicit OrderClient(std::uint16_t port) : fd_(tcp_connect(port)) {}

    [[nodiscard]] std::optional<LoginStatus> login(ClientId c);
    [[nodiscard]] bool send(const Command& c);
    [[nodiscard]] bool send_raw(std::span<const std::byte> b) { return write_all(fd_.get(), b); }
    // Next message, or nullopt on timeout, EOF or garbage (see closed()).
    std::optional<Message> receive(int timeout_ms = 2000);
    // Skips anything that is not a report.
    std::optional<Report> report(int timeout_ms = 2000);
    [[nodiscard]] bool closed() const noexcept { return closed_; }
    [[nodiscard]] int fd() const noexcept { return fd_.get(); }

  private:
    Fd fd_;
    std::vector<std::byte> buf_;
    std::size_t pos_{0};
    bool closed_{false};
};

// One request, one reply, over a fresh or kept connection.
std::optional<RecoveryReply> request_recovery(const Fd& fd, const RecoveryRequest& r);

}  // namespace titan::net
