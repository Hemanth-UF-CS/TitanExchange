#include "titan/networking/client.hpp"

#include <poll.h>

#include <array>

namespace titan::net {

std::optional<LoginStatus> OrderClient::login(ClientId c) {
    std::array<std::byte, kMaxFrame + kFrameHeader> buf;
    const std::size_t n = encode(buf.data(), Login{kProtocolVersion, c});
    if (!send_raw(std::span(buf).first(n))) return std::nullopt;
    const auto m = receive();
    if (!m || !std::holds_alternative<LoginAck>(*m)) return std::nullopt;
    return std::get<LoginAck>(*m).status;
}

bool OrderClient::send(const Command& c) {
    std::array<std::byte, kMaxFrame + kFrameHeader> buf;
    const std::size_t n = encode(buf.data(), OrderRequest{c});
    return send_raw(std::span(buf).first(n));
}

std::optional<Message> OrderClient::receive(int timeout_ms) {
    for (;;) {
        std::span<const std::byte> body;
        std::size_t used = 0;
        const FrameState st = split(std::span(buf_).subspan(pos_), body, used);
        if (st == FrameState::Complete) {
            pos_ += used;
            return decode(body);
        }
        if (st == FrameState::Invalid) {
            closed_ = true;
            return std::nullopt;
        }
        buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(pos_));
        pos_ = 0;
        pollfd p{fd_.get(), POLLIN, 0};
        if (::poll(&p, 1, timeout_ms) <= 0) return std::nullopt;
        std::array<std::byte, 4096> chunk;
        const IoResult r = read_some(fd_.get(), chunk);
        if (r.status != IoStatus::Ok) {
            closed_ = true;
            return std::nullopt;
        }
        buf_.insert(buf_.end(), chunk.begin(),
                    chunk.begin() + static_cast<std::ptrdiff_t>(r.bytes));
    }
}

std::optional<Report> OrderClient::report(int timeout_ms) {
    while (auto m = receive(timeout_ms)) {
        if (const auto* r = std::get_if<Report>(&*m)) return *r;
    }
    return std::nullopt;
}

std::optional<RecoveryReply> request_recovery(const Fd& fd, const RecoveryRequest& r) {
    std::array<std::byte, kRecoveryRequestSize> req;
    store_request(req.data(), r);
    if (!write_all(fd.get(), req)) return std::nullopt;
    std::array<std::byte, kRecoveryReplyHeader> head;
    if (!read_exact(fd.get(), head)) return std::nullopt;
    std::uint32_t count = 0;
    auto reply = load_reply_header(head, count);
    if (!reply) return std::nullopt;
    std::vector<std::byte> body(std::size_t{count} * kMdMessageSize);
    if (!read_exact(fd.get(), body)) return std::nullopt;
    reply->messages.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto m = load_message(body.data() + i * kMdMessageSize);
        if (!m) return std::nullopt;
        reply->messages.push_back(*m);
    }
    return reply;
}

}  // namespace titan::net
