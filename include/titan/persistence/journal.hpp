#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "titan/matching/command_log.hpp"
#include "titan/persistence/file.hpp"

namespace titan::persist {

// Journal segment layout, little-endian:
//   file header, 36 bytes: magic "TITANJNL" version:u16 record_size:u16 reserved:u32
//                          config_hash:u64 first_seq:u64 crc32c:u32 of the preceding 32 bytes
//   record, 64 bytes:      magic:u16 version:u8 kind:u8 crc32c:u32 seq:u64 command fields (48)
// Records are fixed size, so a damaged record does not hide where the next one starts.
inline constexpr std::uint16_t kJournalVersion = 1;
inline constexpr std::size_t kSegmentHeaderSize = 36;
inline constexpr std::size_t kRecordSize = 64;

struct JournalConfig {
    std::filesystem::path dir;
    Durability durability{Durability::OsCache};
    std::size_t buffer_bytes{256 * 1024};
    std::uint64_t config_hash{0};
};

// Append-only writer. Three watermarks, each a command sequence number:
//   appended  >= written >= durable
// `appended` is in memory, `written` has reached the kernel, `durable` has been synced under the
// configured policy. A server acknowledges after commit(), so under Fsync or FullSync an
// acknowledgement implies durable, and under OsCache only that it survives this process.
class Journal final : public CommandLog {
  public:
    // Starts a new segment whose first record will be `first_seq`.
    static std::unique_ptr<Journal> create(const JournalConfig& cfg, SeqNo first_seq);
    // Continues an existing segment that recovery found intact up to `size` bytes.
    static std::unique_ptr<Journal> resume(const JournalConfig& cfg,
                                           const std::filesystem::path& segment, std::uint64_t size,
                                           SeqNo next_seq);

    bool append(SeqNo seq, const Command& c) override;
    bool commit() override;
    // Commits, closes the current segment and starts another at the next sequence number.
    [[nodiscard]] bool rotate();

    [[nodiscard]] SeqNo appended() const noexcept { return appended_; }
    [[nodiscard]] SeqNo written() const noexcept { return written_; }
    [[nodiscard]] SeqNo durable() const noexcept { return durable_; }

  private:
    explicit Journal(const JournalConfig& cfg);
    bool open_segment(SeqNo first_seq);
    bool write_out();

    JournalConfig cfg_;
    AppendFile file_;
    std::vector<std::byte> buf_;
    SeqNo appended_{0};
    SeqNo written_{0};
    SeqNo durable_{0};
    bool failed_{false};
};

enum class ScanStatus : std::uint8_t {
    Clean,     // ends exactly at a record boundary
    TornTail,  // incomplete or unreadable data at the end, nothing valid after it
    Corrupt,   // unreadable data with valid records after it: not something a crash produces
    BadHeader,
    OutOfSequence,
};

struct SegmentScan {
    ScanStatus status{ScanStatus::Clean};
    SeqNo first_seq{0};
    SeqNo last_seq{0};               // 0 if empty
    std::uint64_t valid_bytes{0};    // offset up to which everything checked out
    std::uint64_t dropped_bytes{0};  // after that
};

void encode_record(std::byte* out, SeqNo seq, const Command& c) noexcept;
[[nodiscard]] bool decode_record(const std::byte* in, SeqNo& seq, Command& c) noexcept;

// Reads one segment, calling `fn` for each valid record in order until the first problem.
SegmentScan scan_segment(std::span<const std::byte> data, std::uint64_t config_hash,
                         const std::function<void(SeqNo, const Command&)>& fn);

std::filesystem::path segment_path(const std::filesystem::path& dir, SeqNo first_seq);
// Sorted by first sequence number.
std::vector<std::filesystem::path> list_segments(const std::filesystem::path& dir);

}  // namespace titan::persist
