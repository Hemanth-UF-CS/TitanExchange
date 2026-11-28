#include <unistd.h>

#include <filesystem>

#include "harness.hpp"
#include "titan/core/crc32c.hpp"
#include "titan/persistence/recovery.hpp"
#include "titan/sim/workload.hpp"

namespace titan::bench {

using namespace titan::persist;
namespace fs = std::filesystem;

namespace {

struct Scratch {
    Scratch() {
        std::string t = (fs::temp_directory_path() / "titan-bench-XXXXXX").string();
        path = ::mkdtemp(t.data());
    }
    ~Scratch() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    fs::path path;
};

void commits(Report& rep, Durability d, const char* name, std::size_t batch, std::size_t count) {
    std::vector<std::uint32_t> lat;
    std::vector<double> rate;
    const Command c;
    const int reps = std::min(rep.options().repetitions, 3);
    for (int r = 0; r < reps; ++r) {
        Scratch dir;
        JournalConfig jc;
        jc.dir = dir.path;
        jc.durability = d;
        auto j = Journal::create(jc, 1);
        SeqNo seq = 0;
        const std::uint64_t start = ticks();
        for (std::size_t i = 0; i < count; ++i) {
            const std::uint64_t t0 = ticks();
            for (std::size_t k = 0; k < batch; ++k) keep(j->append(++seq, c));
            keep(j->commit());
            lat.push_back(static_cast<std::uint32_t>(ticks() - t0));
        }
        const double s = static_cast<double>(ticks() - start) * ns_per_tick() * 1e-9;
        rate.push_back(static_cast<double>(count * batch) / s / 1e6);
    }
    Row row("journal", "commit", name);
    row.num("batch", static_cast<double>(batch)).spread("mcmds", rate);
    row.latency("commit_", percentiles(lat));
    rep.add(row);
}

}  // namespace

void bench_journal(Report& rep) {
    {
        std::vector<std::byte> buf(64 * 1024);
        for (const bool hw : {false, true}) {
            std::vector<double> gbs;
            for (int r = -1; r < rep.options().repetitions; ++r) {
                std::uint32_t acc = 0;
                const std::uint64_t t0 = ticks();
                for (int i = 0; i < 1'000; ++i) {
                    acc ^= hw ? crc32c(buf, acc) : crc32c_software(buf, acc);
                }
                const double s = static_cast<double>(ticks() - t0) * ns_per_tick() * 1e-9;
                keep(acc);
                if (r >= 0) gbs.push_back(static_cast<double>(buf.size()) * 1'000 / s / 1e9);
            }
            rep.add(Row("journal", "crc32c", hw ? "instruction" : "table").spread("gb_s", gbs));
        }
    }
    const bool q = rep.options().quick;
    commits(rep, Durability::Buffered, "buffered", 64, q ? 2'000 : 20'000);
    commits(rep, Durability::OsCache, "os cache (write)", 1, q ? 5'000 : 50'000);
    commits(rep, Durability::OsCache, "os cache (write)", 64, q ? 2'000 : 20'000);
    commits(rep, Durability::Fsync, "fsync", 1, q ? 200 : 2'000);
    commits(rep, Durability::Fsync, "fsync", 64, q ? 200 : 2'000);
    commits(rep, Durability::FullSync, "full sync", 1, q ? 30 : 200);
    commits(rep, Durability::FullSync, "full sync", 64, q ? 30 : 200);
    {
        // Recovery speed: replay a journal of 500k mixed commands.
        Scratch dir;
        EngineConfig cfg;
        cfg.instruments.resize(4);
        cfg.clients.resize(8);
        cfg.max_orders = 1U << 16;
        const std::size_t n = q ? 100'000 : 500'000;
        JournalConfig jc;
        jc.dir = dir.path;
        {
            FlatEngine e(cfg);
            jc.config_hash = e.config_hash();
            auto j = Journal::create(jc, 1);
            sim::Workload w({});
            for (std::size_t i = 0; i < n; ++i) {
                const Command c = w.next();
                keep(j->append(i + 1, c));
                e.process(c, w);
            }
            keep(j->commit());
        }
        std::vector<double> rate;
        for (int r = -1; r < rep.options().repetitions; ++r) {
            RecoveryInfo info;
            const std::uint64_t t0 = ticks();
            const auto e = recover<FlatEngine>(
                dir.path, [&] { return std::make_unique<FlatEngine>(cfg); }, info);
            const double s = static_cast<double>(ticks() - t0) * ns_per_tick() * 1e-9;
            keep(e->state_hash());
            if (r >= 0) rate.push_back(static_cast<double>(n) / s / 1e6);
        }
        rep.add(Row("journal", "recovery (read, verify, replay)", "flat").spread("mcmds", rate));
    }
}

}  // namespace titan::bench
