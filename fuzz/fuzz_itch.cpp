// Frames, decodes and rebuilds arbitrary bytes with both builders; they must agree.
#include <cstdlib>
#include <span>

#include "driver.hpp"
#include "titan/marketdata/itch/book_builder.hpp"
#include "titan/marketdata/itch/framing.hpp"
#include "titan/marketdata/itch/reference_builder.hpp"

using namespace titan::itch;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    BookBuilder::Config cfg;
    cfg.max_orders = 4096;
    cfg.ladder.window = 64;
    BookBuilder fast(cfg);
    ReferenceBuilder ref;
    FrameView frames(std::as_bytes(std::span(data, size)));
    std::span<const std::byte> msg;
    for (;;) {
        const FrameStatus s = frames.next(msg);
        if (s == FrameStatus::EndOfSession) continue;
        if (s != FrameStatus::Message) break;
        if (decode(msg, fast) != decode(msg, ref)) std::abort();
        if (fast.feed().anomalies.capacity != 0) return 0;
    }
    if (fast.open_orders() != ref.open_orders()) std::abort();
    if (!(fast.feed().anomalies == ref.feed().anomalies)) std::abort();
    if (fast.digest() != ref.digest()) std::abort();
    return 0;
}
