#include "titan/persistence/recovery.hpp"

#include <cstdio>
#include <cstring>

namespace titan::persist {

namespace {
constexpr char kMagic[8] = {'T', 'I', 'T', 'A', 'N', 'S', 'N', 'P'};
}

std::vector<std::byte> encode_snapshot(const SnapshotFile& s) {
    std::vector<std::byte> out(kSnapshotHeader);
    std::byte* p = out.data();
    std::memcpy(p, kMagic, 8);
    store_le(p + 8, kSnapshotVersion);
    store_le(p + 10, std::uint16_t{0});
    store_le(p + 12, static_cast<std::uint32_t>(s.payload.size()));
    store_le(p + 16, s.config_hash);
    store_le(p + 24, s.seq);
    store_le(p + 32, s.state_hash);
    out.insert(out.end(), s.payload.begin(), s.payload.end());
    const std::uint32_t crc = crc32c(out);
    out.resize(out.size() + 4);
    store_le(out.data() + out.size() - 4, crc);
    return out;
}

std::optional<SnapshotFile> decode_snapshot(std::span<const std::byte> data) {
    if (data.size() < kSnapshotHeader + 4) return std::nullopt;
    const std::byte* p = data.data();
    if (std::memcmp(p, kMagic, 8) != 0) return std::nullopt;
    if (load_le<std::uint16_t>(p + 8) != kSnapshotVersion) return std::nullopt;
    const std::size_t payload = load_le<std::uint32_t>(p + 12);
    if (data.size() != kSnapshotHeader + payload + 4) return std::nullopt;
    if (load_le<std::uint32_t>(p + data.size() - 4) != crc32c(data.first(data.size() - 4))) {
        return std::nullopt;
    }
    SnapshotFile s;
    s.config_hash = load_le<std::uint64_t>(p + 16);
    s.seq = load_le<std::uint64_t>(p + 24);
    s.state_hash = load_le<std::uint64_t>(p + 32);
    s.payload.assign(data.begin() + kSnapshotHeader, data.end() - 4);
    return s;
}

std::filesystem::path snapshot_path(const std::filesystem::path& dir, SeqNo seq) {
    char name[40];
    std::snprintf(name, sizeof name, "snapshot-%020llu.tsnap",
                  static_cast<unsigned long long>(seq));
    return dir / name;
}

std::vector<std::filesystem::path> list_snapshots(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> out;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
        const std::string n = e.path().filename().string();
        if (n.starts_with("snapshot-") && n.ends_with(".tsnap")) out.push_back(e.path());
    }
    std::sort(out.rbegin(), out.rend());
    return out;
}

namespace detail {

bool replay_segments(const std::filesystem::path& dir, const Replayer& r, RecoveryInfo& info) {
    const auto segments = list_segments(dir);
    const auto refuse = [&](RecoveryStatus s, const std::filesystem::path& p, const char* why) {
        info.status = s;
        info.detail = p.filename().string() + ": " + why;
        return false;
    };
    SeqNo prev_last = 0;
    bool have_prev = false;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const bool last = i + 1 == segments.size();
        const auto bytes = read_file(segments[i]);
        if (!bytes) return refuse(RecoveryStatus::Corrupt, segments[i], "unreadable");
        bool gap = false;
        const SegmentScan s = scan_segment(*bytes, r.config_hash, [&](SeqNo seq, const Command& c) {
            const SeqNo at = r.position();
            if (seq <= at || gap) return;  // already in the snapshot
            if (seq != at + 1) {
                gap = true;
                return;
            }
            r.apply(c);
            ++info.replayed;
        });
        switch (s.status) {
            case ScanStatus::Clean:
                break;
            case ScanStatus::TornTail:
                if (!last) {
                    return refuse(RecoveryStatus::Corrupt, segments[i],
                                  "damaged tail, but a later segment exists");
                }
                break;
            case ScanStatus::BadHeader:
                return refuse(RecoveryStatus::Mismatch, segments[i],
                              "unreadable header or different configuration");
            case ScanStatus::Corrupt:
                return refuse(RecoveryStatus::Corrupt, segments[i],
                              "unreadable record followed by valid ones");
            case ScanStatus::OutOfSequence:
                return refuse(RecoveryStatus::Corrupt, segments[i], "record out of sequence");
        }
        if (gap) return refuse(RecoveryStatus::Corrupt, segments[i], "missing records before this");
        if (s.first_seq != 0) {
            if (have_prev && s.first_seq != prev_last + 1) {
                return refuse(RecoveryStatus::Corrupt, segments[i], "gap between segments");
            }
            if (s.first_seq > r.position() + 1) {
                return refuse(RecoveryStatus::Corrupt, segments[i], "missing records before this");
            }
            have_prev = true;
            prev_last = s.last_seq != 0 ? s.last_seq : s.first_seq - 1;
        }
        info.torn_bytes += s.dropped_bytes;
        info.tail_segment = segments[i];
        info.tail_bytes = s.valid_bytes;
        info.status = RecoveryStatus::Recovered;
    }
    // A snapshot newer than the last journal record means journal data went missing after it was
    // synced: rotation syncs the journal before any snapshot that covers it is written.
    if (have_prev && prev_last < r.position()) {
        return refuse(RecoveryStatus::Corrupt, segments.back(), "journal ends before the snapshot");
    }
    return true;
}

}  // namespace detail

std::unique_ptr<Journal> continue_journal(const JournalConfig& cfg, const RecoveryInfo& info,
                                          SeqNo next_seq) {
    if (info.tail_segment.empty()) return Journal::create(cfg, next_seq);
    if (info.tail_bytes < kSegmentHeaderSize) {
        // Only a partial header made it to disk; the segment never held a record.
        std::error_code ec;
        std::filesystem::remove(info.tail_segment, ec);
        return Journal::create(cfg, next_seq);
    }
    return Journal::resume(cfg, info.tail_segment, info.tail_bytes, next_seq);
}

}  // namespace titan::persist
