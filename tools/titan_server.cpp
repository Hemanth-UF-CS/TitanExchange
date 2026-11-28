// Runs the exchange until SIGINT or SIGTERM.
//   titan_server [--dir DIR] [--durability buffered|os|fsync|full] [--snapshot-every N]
//                [--port N] [--recovery-port N] [--md-port N] [--busy]
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "exchange_config.hpp"
#include "titan/networking/server.hpp"
#include "titan/persistence/recovery.hpp"

using namespace titan;

int main(int argc, char** argv) {
    net::ServerConfig sc;
    persist::JournalConfig jc;
    std::uint64_t snapshot_every = 100'000;
    for (int i = 1; i < argc; ++i) {
        const auto is = [&](const char* name) { return std::strcmp(argv[i], name) == 0; };
        if (is("--busy")) {
            sc.busy_poll = true;
            continue;
        }
        if (i + 1 == argc) {
            std::fprintf(stderr, "missing value for %s\n", argv[i]);
            return 2;
        }
        const char* v = argv[i + 1];
        if (is("--dir")) {
            jc.dir = v;
        } else if (is("--durability")) {
            const struct {
                const char* name;
                persist::Durability d;
            } levels[] = {{"buffered", persist::Durability::Buffered},
                          {"os", persist::Durability::OsCache},
                          {"fsync", persist::Durability::Fsync},
                          {"full", persist::Durability::FullSync}};
            bool found = false;
            for (const auto& l : levels) {
                if (std::strcmp(v, l.name) == 0) {
                    jc.durability = l.d;
                    found = true;
                }
            }
            if (!found) {
                std::fprintf(stderr, "unknown durability %s\n", v);
                return 2;
            }
        } else if (is("--snapshot-every")) {
            snapshot_every = std::strtoull(v, nullptr, 10);
        } else if (is("--port")) {
            sc.order_port = static_cast<std::uint16_t>(std::strtoul(v, nullptr, 10));
        } else if (is("--recovery-port")) {
            sc.recovery_port = static_cast<std::uint16_t>(std::strtoul(v, nullptr, 10));
        } else if (is("--md-port")) {
            sc.md_port = static_cast<std::uint16_t>(std::strtoul(v, nullptr, 10));
        } else {
            std::fprintf(stderr, "unknown option %s\n", argv[i]);
            return 2;
        }
        ++i;
    }

    // Block the signals before any thread exists so that only sigwait sees them.
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &set, nullptr);

    const EngineConfig cfg = demo_config();
    auto engine = std::make_unique<FlatEngine>(cfg);
    std::unique_ptr<persist::Persistence> log;
    if (!jc.dir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(jc.dir, ec);
        persist::RecoveryInfo info;
        engine = persist::recover<FlatEngine>(
            jc.dir, [&] { return std::make_unique<FlatEngine>(cfg); }, info);
        if (!engine) {
            std::fprintf(stderr, "refusing to start: %s\n", info.detail.c_str());
            return 1;
        }
        jc.config_hash = engine->config_hash();
        auto journal = persist::continue_journal(jc, info, engine->command_seq() + 1);
        if (!journal) {
            std::fprintf(stderr, "cannot open the journal in %s\n", jc.dir.c_str());
            return 1;
        }
        std::printf("recovered to command %llu (snapshot %llu, replayed %llu, torn bytes %llu)\n",
                    static_cast<unsigned long long>(engine->command_seq()),
                    static_cast<unsigned long long>(info.snapshot_seq),
                    static_cast<unsigned long long>(info.replayed),
                    static_cast<unsigned long long>(info.torn_bytes));
        log =
            std::make_unique<persist::Persistence>(std::move(journal), jc, *engine, snapshot_every);
    }
    net::ExchangeServer server(*engine, log.get(), sc);
    server.start();
    std::printf("orders 127.0.0.1:%u  recovery 127.0.0.1:%u  market data udp:%u\n",
                server.order_port(), server.recovery_port(), sc.md_port);
    std::fflush(stdout);
    int sig = 0;
    sigwait(&set, &sig);
    server.stop();
    const net::ServerStats& st = server.stats();
    std::printf("commands %llu  events %llu  batches %llu  state %016llx\n",
                static_cast<unsigned long long>(st.commands.load()),
                static_cast<unsigned long long>(st.events.load()),
                static_cast<unsigned long long>(st.batches.load()),
                static_cast<unsigned long long>(engine->state_hash()));
    if (server.failed()) {
        std::fprintf(stderr, "journal failure: order processing had stopped\n");
        return 1;
    }
    return 0;
}
