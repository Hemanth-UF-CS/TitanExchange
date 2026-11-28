// Order entry frames, market data packets and recovery messages from arbitrary bytes.
#include <array>
#include <cstdlib>
#include <cstring>
#include <span>

#include "driver.hpp"
#include "titan/networking/md_feed.hpp"
#include "titan/networking/protocol.hpp"

using namespace titan;
using namespace titan::net;

namespace {
// Whatever decodes must encode back to the same bytes.
void round_trip(std::span<const std::byte> body) {
    const auto m = decode(body);
    if (!m) return;
    std::array<std::byte, kMaxFrame + kFrameHeader> buf;
    const std::size_t n = std::visit([&](const auto& x) { return encode(buf.data(), x); }, *m);
    if (n != body.size() + kFrameHeader) std::abort();
    if (std::memcmp(buf.data() + kFrameHeader, body.data(), body.size()) != 0) std::abort();
}
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    std::span<const std::byte> in = std::as_bytes(std::span(data, size));
    std::span<const std::byte> rest = in;
    std::span<const std::byte> body;
    std::size_t used = 0;
    while (split(rest, body, used) == FrameState::Complete) {
        round_trip(body);
        rest = rest.subspan(used);
    }

    FeedClient client({4, 64, 32, 1});
    while (in.size() >= kMdHeaderSize) {
        // First byte picks how much of the input becomes the next packet.
        const std::size_t n =
            std::min(in.size(), std::size_t{load_le<std::uint8_t>(in.data())} * 4);
        client.on_packet(in.first(n));
        if (n == 0) break;
        in = in.subspan(n);
        (void)client.take_request();
        std::uint32_t count = 0;
        if (auto r = load_reply_header(in, count)) {
            in = in.subspan(kRecoveryReplyHeader);
            while (count-- > 0 && in.size() >= kMdMessageSize) {
                if (const auto m = load_message(in.data())) r->messages.push_back(*m);
                in = in.subspan(kMdMessageSize);
            }
            client.on_reply(*r);
        }
        (void)load_request(in);
    }
    for (std::uint16_t s = 0; s < 4; ++s) {
        if (!client.books().book(SymbolId{s}).valid()) std::abort();
    }
    return 0;
}
