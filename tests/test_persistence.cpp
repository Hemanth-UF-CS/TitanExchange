#include <doctest/doctest.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <csignal>
#include <cstring>
#include <fstream>
#include <map>

#include "engine_fixture.hpp"
#include "titan/networking/client.hpp"
#include "titan/networking/server.hpp"
#include "titan/persistence/recovery.hpp"

using namespace titan;
using namespace titan::persist;
using namespace titan::test;
namespace fs = std::filesystem;

namespace {

class TempDir {
  public:
    TempDir() {
        std::string t = (fs::temp_directory_path() / "titan-XXXXXX").string();
        path_ = ::mkdtemp(t.data());
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    [[nodiscard]] const fs::path& path() const { return path_; }

  private:
    fs::path path_;
};

// Commands plus the state hash the engine must have after each prefix.
struct Tape {
    EngineConfig cfg = small_config(2, 4);
    std::vector<Command> commands;
    std::vector<std::uint64_t> hash;  // hash[n] = state after n commands

    explicit Tape(std::size_t n) {
        FlatEngine e(cfg);
        sim::WorkloadConfig wc;
        wc.symbols = 2;
        wc.clients = 4;
        wc.target_open = 60;
        wc.pct_garbage = 5;
        sim::Workload w(wc);
        hash.push_back(e.state_hash());
        for (std::size_t i = 0; i < n; ++i) {
            commands.push_back(w.next());
            e.process(commands.back(), w);
            hash.push_back(e.state_hash());
        }
    }
    [[nodiscard]] auto maker() const {
        return [this] { return std::make_unique<FlatEngine>(cfg); };
    }
    [[nodiscard]] JournalConfig journal(const fs::path& dir,
                                        Durability d = Durability::OsCache) const {
        JournalConfig j;
        j.dir = dir;
        j.durability = d;
        j.config_hash = FlatEngine(cfg).config_hash();
        return j;
    }
};

// Runs commands [from, to) through an engine with persistence.
void run(const Tape& t, FlatEngine& e, Persistence& p, std::size_t to) {
    NullSink sink;
    while (e.command_seq() < to) {
        const Command& c = t.commands[e.command_seq()];
        REQUIRE(p.append(e.command_seq() + 1, c));
        e.process(c, sink);
        REQUIRE(p.commit());
    }
}

void spill(const fs::path& p, std::span<const std::byte> data) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

}  // namespace

TEST_CASE("crc32c check value and agreement with the table version") {
    const char* s = "123456789";
    const auto bytes = std::as_bytes(std::span(s, 9));
    CHECK(crc32c(bytes) == 0xe3069283U);
    CHECK(crc32c_software(bytes) == 0xe3069283U);
    MESSAGE("crc32c instruction in use: " << crc32c_is_hardware());
    Rng rng(1);
    std::vector<std::byte> buf(300);
    for (auto& b : buf) b = static_cast<std::byte>(rng.next());
    for (std::size_t off = 0; off < 9; ++off) {
        for (std::size_t n = 0; n + off <= buf.size(); ++n) {
            const auto v = std::span(buf).subspan(off, n);
            REQUIRE(crc32c(v) == crc32c_software(v));
        }
    }
    const auto whole = std::span(buf);
    CHECK(crc32c(whole.subspan(100), crc32c(whole.first(100))) == crc32c(whole));
}

TEST_CASE("record codec: round trip, and any flipped bit is detected") {
    Tape t(50);
    std::byte rec[kRecordSize];
    for (std::size_t i = 0; i < t.commands.size(); ++i) {
        encode_record(rec, i + 1, t.commands[i]);
        SeqNo seq = 0;
        Command c;
        REQUIRE(decode_record(rec, seq, c));
        CHECK(seq == i + 1);
        CHECK(std::memcmp(&c, &t.commands[i], sizeof c) == 0);
        for (std::size_t bit = 0; bit < kRecordSize * 8; ++bit) {
            rec[bit / 8] ^= static_cast<std::byte>(1U << bit % 8);
            CHECK_FALSE(decode_record(rec, seq, c));
            rec[bit / 8] ^= static_cast<std::byte>(1U << bit % 8);
        }
    }
}

TEST_CASE("journal replay reproduces the state") {
    Tape t(5'000);
    TempDir dir;
    const JournalConfig jc = t.journal(dir.path());
    {
        FlatEngine e(t.cfg);
        Persistence p(Journal::create(jc, 1), jc, e, 0);
        run(t, e, p, t.commands.size());
    }
    RecoveryInfo info;
    const auto e = recover<FlatEngine>(dir.path(), t.maker(), info);
    REQUIRE(e);
    CHECK(info.status == RecoveryStatus::Recovered);
    CHECK(info.replayed == 5'000);
    CHECK(info.torn_bytes == 0);
    CHECK(e->state_hash() == t.hash[5'000]);
    // The other implementation replays the same journal to the same state.
    const auto ref = recover<ReferenceEngine>(
        dir.path(), [&] { return std::make_unique<ReferenceEngine>(t.cfg); }, info);
    REQUIRE(ref);
    CHECK(ref->state_hash() == t.hash[5'000]);
}

TEST_CASE("an empty directory is a fresh start") {
    Tape t(0);
    TempDir dir;
    RecoveryInfo info;
    const auto e = recover<FlatEngine>(dir.path(), t.maker(), info);
    REQUIRE(e);
    CHECK(info.status == RecoveryStatus::Fresh);
    CHECK(e->command_seq() == 0);
}

TEST_CASE("truncation at every byte offset recovers the longest intact prefix") {
    Tape t(40);
    TempDir dir;
    const JournalConfig jc = t.journal(dir.path());
    {
        FlatEngine e(t.cfg);
        Persistence p(Journal::create(jc, 1), jc, e, 0);
        run(t, e, p, 40);
    }
    const fs::path seg = list_segments(dir.path()).at(0);
    const auto full = *read_file(seg);
    REQUIRE(full.size() == kSegmentHeaderSize + 40 * kRecordSize);
    for (std::size_t cut = 0; cut <= full.size(); ++cut) {
        CAPTURE(cut);
        spill(seg, std::span(full).first(cut));
        const std::size_t want =
            cut < kSegmentHeaderSize ? 0 : (cut - kSegmentHeaderSize) / kRecordSize;
        RecoveryInfo info;
        const auto e = recover<FlatEngine>(dir.path(), t.maker(), info);
        REQUIRE(e);
        REQUIRE(e->command_seq() == want);
        REQUIRE(e->state_hash() == t.hash[want]);
        if (cut % 37 == 0) {  // continue from here and finish the tape
            {
                Persistence p(continue_journal(jc, info, want + 1), jc, *e, 0);
                run(t, *e, p, 40);
            }
            const auto again = recover<FlatEngine>(dir.path(), t.maker(), info);
            REQUIRE(again);
            CHECK(again->state_hash() == t.hash[40]);
            CHECK(info.torn_bytes == 0);
        }
    }
}

TEST_CASE("a corrupted byte anywhere is never silently accepted") {
    Tape t(12);
    TempDir dir;
    const JournalConfig jc = t.journal(dir.path());
    {
        FlatEngine e(t.cfg);
        Persistence p(Journal::create(jc, 1), jc, e, 0);
        run(t, e, p, 12);
    }
    const fs::path seg = list_segments(dir.path()).at(0);
    const auto full = *read_file(seg);
    const std::size_t last_record = full.size() - kRecordSize;
    for (std::size_t i = 0; i < full.size(); ++i) {
        for (const int flip : {0x01, 0x80, 0xff}) {
            CAPTURE(i);
            auto bad = full;
            bad[i] ^= static_cast<std::byte>(flip);
            spill(seg, bad);
            RecoveryInfo info;
            const auto e = recover<FlatEngine>(dir.path(), t.maker(), info);
            if (i < kSegmentHeaderSize) {
                REQUIRE_FALSE(e);
                REQUIRE(info.status == RecoveryStatus::Mismatch);
            } else if (i < last_record) {
                REQUIRE_FALSE(e);
                REQUIRE(info.status == RecoveryStatus::Corrupt);
            } else {
                // Indistinguishable from a torn final write; only the last record is dropped.
                REQUIRE(e);
                REQUIRE(e->state_hash() == t.hash[11]);
                REQUIRE(info.torn_bytes == kRecordSize);
            }
        }
    }
}

TEST_CASE("a zero-filled tail is treated as torn") {
    Tape t(10);
    TempDir dir;
    const JournalConfig jc = t.journal(dir.path());
    {
        FlatEngine e(t.cfg);
        Persistence p(Journal::create(jc, 1), jc, e, 0);
        run(t, e, p, 10);
    }
    const fs::path seg = list_segments(dir.path()).at(0);
    auto data = *read_file(seg);
    data.resize(data.size() + 4096);
    spill(seg, data);
    RecoveryInfo info;
    const auto e = recover<FlatEngine>(dir.path(), t.maker(), info);
    REQUIRE(e);
    CHECK(e->state_hash() == t.hash[10]);
    CHECK(info.torn_bytes == 4096);
}

TEST_CASE("snapshots shorten replay and bad ones are skipped") {
    Tape t(1'000);
    TempDir dir;
    const JournalConfig jc = t.journal(dir.path());
    {
        FlatEngine e(t.cfg);
        Persistence p(Journal::create(jc, 1), jc, e, 300);
        run(t, e, p, 1'000);
    }
    const auto snaps = list_snapshots(dir.path());
    REQUIRE(snaps.size() == 3);
    REQUIRE(list_segments(dir.path()).size() == 4);
    RecoveryInfo info;
    auto e = recover<FlatEngine>(dir.path(), t.maker(), info);
    REQUIRE(e);
    CHECK(info.snapshot_seq == 900);
    CHECK(info.replayed == 100);
    CHECK(e->state_hash() == t.hash[1'000]);

    auto bytes = *read_file(snaps[0]);
    bytes[bytes.size() / 2] ^= std::byte{1};
    spill(snaps[0], bytes);
    e = recover<FlatEngine>(dir.path(), t.maker(), info);
    REQUIRE(e);
    CHECK(info.snapshots_rejected == 1);
    CHECK(info.snapshot_seq == 600);
    CHECK(info.replayed == 400);
    CHECK(e->state_hash() == t.hash[1'000]);

    // A well-formed snapshot whose contents do not match its own state hash.
    auto forged = *decode_snapshot(*read_file(snaps[1]));
    forged.state_hash ^= 1;
    spill(snaps[1], encode_snapshot(forged));
    e = recover<FlatEngine>(dir.path(), t.maker(), info);
    REQUIRE(e);
    CHECK(info.snapshot_seq == 300);
    CHECK(e->state_hash() == t.hash[1'000]);

    for (const auto& s : snaps) fs::remove(s);
    e = recover<FlatEngine>(dir.path(), t.maker(), info);
    REQUIRE(e);
    CHECK(info.replayed == 1'000);
    CHECK(e->state_hash() == t.hash[1'000]);
}

TEST_CASE("missing pieces are refused, not papered over") {
    Tape t(1'000);
    TempDir dir;
    const JournalConfig jc = t.journal(dir.path());
    {
        FlatEngine e(t.cfg);
        Persistence p(Journal::create(jc, 1), jc, e, 300);
        run(t, e, p, 1'000);
    }
    const auto segs = list_segments(dir.path());
    RecoveryInfo info;
    const auto without = [&](const fs::path& p, auto&& body) {
        const auto keep = *read_file(p);
        fs::remove(p);
        body();
        spill(p, keep);
    };
    without(segs[2], [&] {
        CHECK_FALSE(recover<FlatEngine>(dir.path(), t.maker(), info));
        CHECK(info.status == RecoveryStatus::Corrupt);
    });
    without(segs[3], [&] {  // the newest segment, which the 900 snapshot does not cover
        const auto e = recover<FlatEngine>(dir.path(), t.maker(), info);
        // Segment three ends exactly at the snapshot, so this is a consistent, shorter history.
        REQUIRE(e);
        CHECK(e->command_seq() == 900);
    });
    const auto tail = *read_file(segs[1]);
    spill(segs[1], std::span(tail).first(tail.size() - 10));
    CHECK_FALSE(recover<FlatEngine>(dir.path(), t.maker(), info));
    CHECK(info.status == RecoveryStatus::Corrupt);
    spill(segs[1], tail);

    EngineConfig other = t.cfg;
    other.instruments[0].tick = 5;
    CHECK_FALSE(
        recover<FlatEngine>(dir.path(), [&] { return std::make_unique<FlatEngine>(other); }, info));
    CHECK(info.status == RecoveryStatus::Mismatch);
}

TEST_CASE("a torn final header still exposes a missing segment") {
    Tape t(6);
    TempDir dir;
    const JournalConfig jc = t.journal(dir.path());
    {
        FlatEngine e(t.cfg);
        Persistence p(Journal::create(jc, 1), jc, e, 2);
        run(t, e, p, 6);
    }
    const auto segs = list_segments(dir.path());
    REQUIRE(segs.size() == 4);
    for (const auto& snap : list_snapshots(dir.path())) fs::remove(snap);
    const auto tail = *read_file(segs.back());
    spill(segs.back(), std::span(tail).first(kSegmentHeaderSize - 1));

    RecoveryInfo info;
    auto state = recover<FlatEngine>(dir.path(), t.maker(), info);
    REQUIRE(state);
    CHECK(state->state_hash() == t.hash[6]);

    REQUIRE(fs::remove(segs[2]));
    CHECK_FALSE(recover<FlatEngine>(dir.path(), t.maker(), info));
    CHECK(info.status == RecoveryStatus::Corrupt);
    CHECK(info.detail.find("gap between segments") != std::string::npos);
}

TEST_CASE("a complete segment's header must agree with its filename") {
    Tape t(3);
    TempDir dir;
    const JournalConfig jc = t.journal(dir.path());
    {
        FlatEngine e(t.cfg);
        Persistence p(Journal::create(jc, 1), jc, e, 0);
        run(t, e, p, 3);
    }
    // Leave the expected name available for a misfiled segment from the same configuration.
    TempDir other;
    const auto misfiled = Journal::create(t.journal(other.path()), 4);
    REQUIRE(misfiled);
    fs::copy_file(segment_path(other.path(), 4), segment_path(dir.path(), 1),
                  fs::copy_options::overwrite_existing);
    RecoveryInfo info;
    CHECK_FALSE(recover<FlatEngine>(dir.path(), t.maker(), info));
    CHECK(info.status == RecoveryStatus::Corrupt);
    CHECK(info.detail.find("header disagrees with filename") != std::string::npos);
}

TEST_CASE("watermarks separate buffered from durable") {
    Tape t(10);
    for (const Durability d :
         {Durability::Buffered, Durability::OsCache, Durability::Fsync, Durability::FullSync}) {
        TempDir dir;
        const auto j = Journal::create(t.journal(dir.path(), d), 1);
        REQUIRE(j);
        REQUIRE(j->append(1, t.commands[0]));
        CHECK(j->appended() == 1);
        CHECK(j->durable() == 0);
        REQUIRE(j->commit());
        const auto on_disk = fs::file_size(list_segments(dir.path()).at(0)) - kSegmentHeaderSize;
        CHECK(on_disk == (d == Durability::Buffered ? 0 : kRecordSize));
        CHECK(j->written() == (d == Durability::Buffered ? 0 : 1));
        CHECK(j->durable() == (d >= Durability::Fsync ? 1 : 0));
        CHECK_FALSE(j->append(5, t.commands[1]));  // gaps are refused
    }
}

TEST_CASE("a failed write poisons the journal") {
    Tape t(200);
    TempDir dir;
    const JournalConfig jc = t.journal(dir.path());
    const pid_t pid = ::fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        ::signal(SIGXFSZ, SIG_IGN);
        const rlimit lim{4096, 4096};
        ::setrlimit(RLIMIT_FSIZE, &lim);
        const auto j = Journal::create(jc, 1);
        SeqNo seq = 1;
        while (seq < 200 && j->append(seq, t.commands[seq - 1]) && j->commit()) ++seq;
        const bool poisoned = seq < 200 && !j->append(seq + 1, t.commands[0]) && !j->commit();
        ::_exit(poisoned ? 0 : 1);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 0);
    RecoveryInfo info;
    const auto e = recover<FlatEngine>(dir.path(), t.maker(), info);
    REQUIRE(e);
    CHECK(e->state_hash() == t.hash[e->command_seq()]);
}

// Children are killed in the middle of a write(2), at a random byte, over and over on the same
// directory. Each survivor must hold every acknowledged command and nothing that never happened.
TEST_CASE("crash injection: SIGKILL mid-write, repeatedly") {
    Tape t(20'000);
    Rng rng(2024);
    for (const std::uint64_t snapshot_every : {0, 400}) {
        TempDir dir;
        const JournalConfig jc = t.journal(dir.path());
        std::size_t crashes = 0;
        std::size_t torn = 0;
        SeqNo position = 0;
        for (int round = 0; round < 60 && position < t.commands.size(); ++round) {
            int fds[2];
            REQUIRE(::pipe(fds) == 0);
            const std::uint64_t budget = 1 + rng.below(60'000);
            const std::uint32_t batch = 1 + rng.below(20);
            const pid_t pid = ::fork();
            REQUIRE(pid >= 0);
            if (pid == 0) {
                ::close(fds[0]);
                RecoveryInfo info;
                auto e = recover<FlatEngine>(dir.path(), t.maker(), info);
                if (!e) ::_exit(3);
                auto journal = continue_journal(jc, info, e->command_seq() + 1);
                if (!journal) ::_exit(4);
                Persistence p(std::move(journal), jc, *e, snapshot_every);
                FailPoint::kill_after_bytes(budget);
                NullSink sink;
                while (e->command_seq() < t.commands.size()) {
                    for (std::uint32_t k = 0; k < batch && e->command_seq() < t.commands.size();
                         ++k) {
                        const Command& c = t.commands[e->command_seq()];
                        if (!p.append(e->command_seq() + 1, c)) ::_exit(5);
                        e->process(c, sink);
                    }
                    if (!p.commit()) ::_exit(6);
                    const SeqNo acked = e->command_seq();
                    if (::write(fds[1], &acked, sizeof acked) != sizeof acked) ::_exit(7);
                }
                ::_exit(0);
            }
            ::close(fds[1]);
            SeqNo acked = position;
            SeqNo v = 0;
            while (::read(fds[0], &v, sizeof v) == sizeof v) acked = v;
            ::close(fds[0]);
            int status = 0;
            ::waitpid(pid, &status, 0);
            CAPTURE(round);
            CAPTURE(status);
            REQUIRE((WIFSIGNALED(status) || WEXITSTATUS(status) == 0));
            crashes += WIFSIGNALED(status);

            RecoveryInfo info;
            const auto e = recover<FlatEngine>(dir.path(), t.maker(), info);
            CAPTURE(info.detail);
            REQUIRE(e);
            REQUIRE(e->command_seq() >= acked);
            REQUIRE(e->state_hash() == t.hash[e->command_seq()]);
            torn += info.torn_bytes != 0;
            position = e->command_seq();
        }
        CHECK(crashes > 30);
        CHECK(torn > 10);
    }
}

TEST_CASE("server: every acknowledged order survives SIGKILL") {
    EngineConfig cfg = small_config();
    for (int round = 0; round < 3; ++round) {
        TempDir dir;
        JournalConfig jc;
        jc.dir = dir.path();
        jc.durability = round == 2 ? Durability::FullSync : Durability::OsCache;
        jc.config_hash = FlatEngine(cfg).config_hash();
        int fds[2];
        REQUIRE(::pipe(fds) == 0);
        const pid_t pid = ::fork();
        REQUIRE(pid >= 0);
        if (pid == 0) {
            FlatEngine e(cfg);
            Persistence p(Journal::create(jc, 1), jc, e, 64);
            net::ExchangeServer server(e, &p, {});
            server.start();
            const std::uint16_t port = server.order_port();
            [[maybe_unused]] const ssize_t n = ::write(fds[1], &port, sizeof port);
            for (;;) ::pause();
        }
        std::uint16_t port = 0;
        REQUIRE(::read(fds[0], &port, sizeof port) == sizeof port);
        std::map<std::uint64_t, Qty> acked;
        {
            net::OrderClient c(port);
            REQUIRE(c.login(ClientId{0}) == net::LoginStatus::Ok);
            for (int i = 0; i < 300; ++i) {
                REQUIRE(c.send(
                    new_order(0, Side::Buy, 900'000 + 100 * (i % 50), static_cast<Qty>(1 + i))));
                if (i > 200 && i % 10 != 0) continue;  // leave some unacknowledged
                while (const auto r = c.report(200)) {
                    if (r->kind == EventKind::Rested) acked[raw(r->order)] = r->leaves;
                    if (acked.size() == static_cast<std::size_t>(i) + 1) break;
                }
            }
            ::kill(pid, SIGKILL);
        }
        int status = 0;
        ::waitpid(pid, &status, 0);
        ::close(fds[0]);
        ::close(fds[1]);
        RecoveryInfo info;
        const auto e = recover<FlatEngine>(
            dir.path(), [&] { return std::make_unique<FlatEngine>(cfg); }, info);
        REQUIRE(e);
        CHECK(acked.size() > 100);
        for (const auto& [id, qty] : acked) {
            const auto o = e->book(SymbolId{0}).find(OrderId{id});
            REQUIRE(o);
            CHECK(o->qty == qty);
        }
    }
}
