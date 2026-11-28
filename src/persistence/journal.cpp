#include "titan/persistence/journal.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "titan/core/crc32c.hpp"
#include "titan/core/endian.hpp"

namespace titan::persist {

namespace {

constexpr char kMagic[8] = {'T', 'I', 'T', 'A', 'N', 'J', 'N', 'L'};
constexpr std::uint16_t kRecordMagic = 0xa55a;
constexpr std::size_t kCrcOffset = 4;

std::uint32_t record_crc(const std::byte* rec) noexcept {
    // Everything except the crc field itself.
    const std::uint32_t head = crc32c(std::span(rec, kCrcOffset));
    return crc32c(std::span(rec + kCrcOffset + 4, kRecordSize - kCrcOffset - 4), head);
}

void encode_header(std::byte* p, std::uint64_t config_hash, SeqNo first_seq) noexcept {
    std::memcpy(p, kMagic, 8);
    store_le(p + 8, kJournalVersion);
    store_le(p + 10, static_cast<std::uint16_t>(kRecordSize));
    store_le(p + 12, std::uint32_t{0});
    store_le(p + 16, config_hash);
    store_le(p + 24, first_seq);
    store_le(p + 32, crc32c(std::span(p, 32)));
}

}  // namespace

void encode_record(std::byte* p, SeqNo seq, const Command& c) noexcept {
    store_le(p, kRecordMagic);
    store_le(p + 2, static_cast<std::uint8_t>(kJournalVersion));
    store_le(p + 3, static_cast<std::uint8_t>(c.kind));
    store_le(p + 8, seq);
    store_le(p + 16, c.ts);
    store_le(p + 24, c.token);
    store_le(p + 32, raw(c.order));
    store_le(p + 40, raw(c.client));
    store_le(p + 44, static_cast<std::uint32_t>(c.price.v));
    store_le(p + 48, c.qty);
    store_le(p + 52, raw(c.symbol));
    store_le(p + 54, static_cast<std::uint8_t>(c.side));
    store_le(p + 55, static_cast<std::uint8_t>(c.type));
    store_le(p + 56, static_cast<std::uint8_t>(c.tif));
    store_le(p + 57, c.arg);
    std::memset(p + 58, 0, 6);
    store_le(p + kCrcOffset, record_crc(p));
}

bool decode_record(const std::byte* p, SeqNo& seq, Command& c) noexcept {
    if (load_le<std::uint16_t>(p) != kRecordMagic) return false;
    if (load_le<std::uint8_t>(p + 2) != kJournalVersion) return false;
    if (load_le<std::uint32_t>(p + kCrcOffset) != record_crc(p)) return false;
    c = Command{};
    c.kind = static_cast<CommandKind>(load_le<std::uint8_t>(p + 3));
    seq = load_le<std::uint64_t>(p + 8);
    c.ts = load_le<std::uint64_t>(p + 16);
    c.token = load_le<std::uint64_t>(p + 24);
    c.order = OrderId{load_le<std::uint64_t>(p + 32)};
    c.client = ClientId{load_le<std::uint32_t>(p + 40)};
    c.price = Price{static_cast<std::int32_t>(load_le<std::uint32_t>(p + 44))};
    c.qty = load_le<std::uint32_t>(p + 48);
    c.symbol = SymbolId{load_le<std::uint16_t>(p + 52)};
    c.side = static_cast<Side>(load_le<std::uint8_t>(p + 54));
    c.type = static_cast<OrdType>(load_le<std::uint8_t>(p + 55));
    c.tif = static_cast<Tif>(load_le<std::uint8_t>(p + 56));
    c.arg = load_le<std::uint8_t>(p + 57);
    return true;
}

Journal::Journal(const JournalConfig& cfg) : cfg_(cfg) {
    buf_.reserve(cfg.buffer_bytes);
}

std::unique_ptr<Journal> Journal::create(const JournalConfig& cfg, SeqNo first_seq) {
    std::unique_ptr<Journal> j(new Journal(cfg));
    j->appended_ = j->written_ = j->durable_ = first_seq - 1;
    if (!j->open_segment(first_seq)) return nullptr;
    return j;
}

std::unique_ptr<Journal> Journal::resume(const JournalConfig& cfg,
                                         const std::filesystem::path& segment, std::uint64_t size,
                                         SeqNo next_seq) {
    std::unique_ptr<Journal> j(new Journal(cfg));
    auto f = AppendFile::open_at(segment, size);
    if (!f) return nullptr;
    j->file_ = std::move(*f);
    // The truncation of a torn tail must not come back after the next crash.
    if (!j->file_.sync(std::max(cfg.durability, Durability::Fsync))) return nullptr;
    j->appended_ = j->written_ = j->durable_ = next_seq - 1;
    return j;
}

bool Journal::open_segment(SeqNo first_seq) {
    auto f = AppendFile::create(segment_path(cfg_.dir, first_seq));
    if (!f) return false;
    file_ = std::move(*f);
    std::byte header[kSegmentHeaderSize];
    encode_header(header, cfg_.config_hash, first_seq);
    if (!file_.write(header)) return false;
    if (cfg_.durability < Durability::Fsync) return true;
    return file_.sync(cfg_.durability) && sync_directory(cfg_.dir);
}

bool Journal::append(SeqNo seq, const Command& c) {
    if (failed_ || seq != appended_ + 1) return false;
    if (buf_.size() + kRecordSize > cfg_.buffer_bytes && !write_out()) return false;
    const std::size_t at = buf_.size();
    buf_.resize(at + kRecordSize);
    encode_record(buf_.data() + at, seq, c);
    appended_ = seq;
    return true;
}

bool Journal::write_out() {
    if (!buf_.empty()) {
        if (!file_.write(buf_)) {
            // The tail of the file is now unknown. Refuse everything from here on; recovery will
            // sort it out from the checksums.
            failed_ = true;
            return false;
        }
        buf_.clear();
    }
    written_ = appended_;
    return true;
}

bool Journal::commit() {
    if (failed_) return false;
    if (cfg_.durability == Durability::Buffered) return true;
    if (!write_out()) return false;
    if (!file_.sync(cfg_.durability)) {
        // After a failed fsync the kernel may have dropped the dirty pages, so retrying and getting
        // success would prove nothing.
        failed_ = true;
        return false;
    }
    if (cfg_.durability >= Durability::Fsync) durable_ = written_;
    return true;
}

bool Journal::rotate() {
    if (failed_ || !write_out()) return false;
    if (!file_.sync(std::max(cfg_.durability, Durability::Fsync))) {
        failed_ = true;
        return false;
    }
    durable_ = written_;
    if (!open_segment(appended_ + 1)) {
        failed_ = true;
        return false;
    }
    return true;
}

SegmentScan scan_segment(std::span<const std::byte> data, std::uint64_t config_hash,
                         const std::function<void(SeqNo, const Command&)>& fn) {
    SegmentScan out;
    if (data.size() < kSegmentHeaderSize) {
        // Crash between creating the file and completing its header.
        out.status = ScanStatus::TornTail;
        out.dropped_bytes = data.size();
        return out;
    }
    const std::byte* p = data.data();
    if (std::memcmp(p, kMagic, 8) != 0 || load_le<std::uint16_t>(p + 8) != kJournalVersion ||
        load_le<std::uint16_t>(p + 10) != kRecordSize ||
        load_le<std::uint32_t>(p + 32) != crc32c(std::span(p, 32)) ||
        load_le<std::uint64_t>(p + 16) != config_hash) {
        out.status = ScanStatus::BadHeader;
        out.dropped_bytes = data.size();
        return out;
    }
    out.first_seq = load_le<std::uint64_t>(p + 24);
    out.valid_bytes = kSegmentHeaderSize;
    SeqNo expect = out.first_seq;
    std::size_t pos = kSegmentHeaderSize;
    for (; data.size() - pos >= kRecordSize; pos += kRecordSize) {
        SeqNo seq = 0;
        Command c;
        if (!decode_record(p + pos, seq, c)) break;
        if (seq != expect) {
            out.status = ScanStatus::OutOfSequence;
            out.dropped_bytes = data.size() - pos;
            return out;
        }
        fn(seq, c);
        out.last_seq = seq;
        out.valid_bytes = pos + kRecordSize;
        ++expect;
    }
    out.dropped_bytes = data.size() - out.valid_bytes;
    if (out.dropped_bytes == 0) return out;
    // A crash leaves damage only at the end. If any later slot holds a valid record, the damage is
    // in the middle and silently dropping what follows would lose acknowledged commands.
    out.status = ScanStatus::TornTail;
    for (pos = out.valid_bytes + kRecordSize; data.size() >= pos + kRecordSize;
         pos += kRecordSize) {
        SeqNo seq = 0;
        Command c;
        if (decode_record(p + pos, seq, c)) {
            out.status = ScanStatus::Corrupt;
            break;
        }
    }
    return out;
}

std::filesystem::path segment_path(const std::filesystem::path& dir, SeqNo first_seq) {
    char name[40];
    std::snprintf(name, sizeof name, "journal-%020llu.tjl",
                  static_cast<unsigned long long>(first_seq));
    return dir / name;
}

std::vector<std::filesystem::path> list_segments(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> out;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
        const std::string n = e.path().filename().string();
        if (n.starts_with("journal-") && n.ends_with(".tjl")) out.push_back(e.path());
    }
    std::sort(out.begin(), out.end());  // zero-padded, so lexicographic order is numeric order
    return out;
}

}  // namespace titan::persist
