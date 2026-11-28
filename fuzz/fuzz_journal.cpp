// Arbitrary bytes as a journal segment and as a snapshot. Accepted records must be in sequence and
// must re-encode to the bytes they came from.
#include <cstdlib>
#include <cstring>
#include <span>

#include "driver.hpp"
#include "titan/core/crc32c.hpp"
#include "titan/persistence/recovery.hpp"

using namespace titan;
using namespace titan::persist;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const auto in = std::as_bytes(std::span(data, size));
    SeqNo next = 0;
    std::size_t n = 0;
    const SegmentScan s = scan_segment(in, 0x1234, [&](SeqNo seq, const Command& c) {
        if (next != 0 && seq != next) std::abort();
        next = seq + 1;
        std::byte rec[kRecordSize];
        encode_record(rec, seq, c);
        SeqNo seq2 = 0;
        Command c2;
        if (!decode_record(rec, seq2, c2) || seq2 != seq) std::abort();
        if (std::memcmp(&c, &c2, sizeof c) != 0) std::abort();
        ++n;
    });
    if (s.valid_bytes + s.dropped_bytes != size) std::abort();
    if (s.valid_bytes != 0 && s.valid_bytes != kSegmentHeaderSize + n * kRecordSize) std::abort();

    if (const auto snap = decode_snapshot(in)) {
        EngineConfig cfg;
        cfg.instruments.resize(1);
        cfg.clients.resize(2);
        cfg.max_orders = 64;
        FlatEngine e(cfg);
        ByteReader r(snap->payload);
        if (e.load(r) && !e.book(SymbolId{0}).valid()) std::abort();
    }
    // Checksums stop random input early, so also load the raw bytes as a snapshot payload.
    EngineConfig cfg;
    cfg.instruments.resize(1);
    cfg.clients.resize(2);
    cfg.max_orders = 64;
    FlatEngine e(cfg);
    ByteReader r(in);
    if (e.load(r) && !e.book(SymbolId{0}).valid()) std::abort();
    return 0;
}
