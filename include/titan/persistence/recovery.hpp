#pragma once

#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>

#include "titan/core/crc32c.hpp"
#include "titan/matching/engine.hpp"
#include "titan/persistence/journal.hpp"

namespace titan::persist {

// Snapshot layout, little-endian:
//   magic "TITANSNP" version:u16 reserved:u16 payload:u32 config_hash:u64 seq:u64 state_hash:u64
//   payload bytes, crc32c:u32 over everything before it
inline constexpr std::uint16_t kSnapshotVersion = 1;
inline constexpr std::size_t kSnapshotHeader = 40;

struct SnapshotFile {
    std::uint64_t config_hash{0};
    SeqNo seq{0};
    std::uint64_t state_hash{0};
    std::vector<std::byte> payload;
};

std::vector<std::byte> encode_snapshot(const SnapshotFile& s);
std::optional<SnapshotFile> decode_snapshot(std::span<const std::byte> data);
std::filesystem::path snapshot_path(const std::filesystem::path& dir, SeqNo seq);
std::vector<std::filesystem::path> list_snapshots(
    const std::filesystem::path& dir);  // newest first

template <class Engine>
bool write_snapshot(const std::filesystem::path& dir, const Engine& e, Durability d) {
    SnapshotFile s;
    s.config_hash = e.config_hash();
    s.seq = e.command_seq();
    s.state_hash = e.state_hash();
    ByteWriter w(s.payload);
    e.save(w);
    return write_atomically(snapshot_path(dir, s.seq), encode_snapshot(s), d);
}

enum class RecoveryStatus : std::uint8_t {
    Fresh,  // nothing on disk
    Recovered,
    Corrupt,   // damage that a crash cannot explain; refuses to guess
    Mismatch,  // files belong to a different engine configuration
};

struct RecoveryInfo {
    RecoveryStatus status{RecoveryStatus::Fresh};
    std::string detail;
    SeqNo snapshot_seq{0};
    std::uint64_t replayed{0};
    std::uint64_t torn_bytes{0};
    std::uint32_t snapshots_rejected{0};
    // Where the journal continues.
    std::filesystem::path tail_segment;
    std::uint64_t tail_bytes{0};
};

namespace detail {

struct Replayer {
    std::uint64_t config_hash{0};
    std::function<SeqNo()> position;
    std::function<void(const Command&)> apply;
};

// Replays every journal record after the engine's position. Checks segment contiguity.
bool replay_segments(const std::filesystem::path& dir, const Replayer& r, RecoveryInfo& info);

}  // namespace detail

// Newest usable snapshot plus journal replay. `make` builds an empty engine; it is called again
// if a snapshot turns out to be unusable. Returns nullptr on Corrupt or Mismatch.
template <class Engine, class Make>
std::unique_ptr<Engine> recover(const std::filesystem::path& dir, Make&& make, RecoveryInfo& info) {
    info = {};
    std::unique_ptr<Engine> engine = make();
    for (const auto& path : list_snapshots(dir)) {
        const auto bytes = read_file(path);
        const auto snap = bytes ? decode_snapshot(*bytes) : std::nullopt;
        if (!snap) {
            ++info.snapshots_rejected;
            continue;
        }
        if (snap->config_hash != engine->config_hash()) {
            info.status = RecoveryStatus::Mismatch;
            info.detail = path.filename().string() + " was written under another configuration";
            return nullptr;
        }
        ByteReader r(snap->payload);
        if (engine->load(r) && r.done() && engine->command_seq() == snap->seq &&
            engine->state_hash() == snap->state_hash) {
            info.snapshot_seq = snap->seq;
            info.status = RecoveryStatus::Recovered;
            break;
        }
        ++info.snapshots_rejected;
        engine = make();
    }
    detail::Replayer rep;
    rep.config_hash = engine->config_hash();
    rep.position = [&] { return engine->command_seq(); };
    rep.apply = [&](const Command& c) {
        NullSink sink;
        engine->process(c, sink);
    };
    if (!detail::replay_segments(dir, rep, info)) return nullptr;
    return engine;
}

// Opens the journal where recovery left off.
std::unique_ptr<Journal> continue_journal(const JournalConfig& cfg, const RecoveryInfo& info,
                                          SeqNo next_seq);

// Journal plus periodic snapshots, as seen by the engine thread.
class Persistence final : public CommandLog {
  public:
    Persistence(std::unique_ptr<Journal> journal, const JournalConfig& cfg,
                const FlatEngine& engine, std::uint64_t snapshot_every)
        : journal_(std::move(journal)), cfg_(cfg), engine_(engine), every_(snapshot_every) {}

    bool append(SeqNo seq, const Command& c) override { return journal_->append(seq, c); }
    bool commit() override {
        if (!journal_->commit()) return false;
        if (every_ == 0 || engine_.command_seq() - last_ < every_) return true;
        last_ = engine_.command_seq();
        // Rotate first: the snapshot then lines up with a segment boundary, and everything it
        // covers has been synced.
        return journal_->rotate() && write_snapshot(cfg_.dir, engine_, cfg_.durability);
    }
    [[nodiscard]] const Journal& journal() const noexcept { return *journal_; }

  private:
    std::unique_ptr<Journal> journal_;
    JournalConfig cfg_;
    const FlatEngine& engine_;
    std::uint64_t every_;
    SeqNo last_{0};
};

}  // namespace titan::persist
