// Order to acknowledgement over loopback TCP, through gateway, rings, engine and back.
//
// Open loop: requests leave on a fixed schedule whether or not earlier ones have been answered,
// and latency is counted from the scheduled time. If the server (or this client) falls behind, the
// delay shows up in the numbers instead of being hidden by a slower offered load.
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <filesystem>
#include <thread>

#include "harness.hpp"
#include "titan/networking/client.hpp"
#include "titan/networking/server.hpp"
#include "titan/persistence/recovery.hpp"

namespace titan::bench {

using namespace titan::net;
namespace fs = std::filesystem;

namespace {

struct Setup {
    const char* variant;
    bool busy;
    bool journal;
    persist::Durability durability;
};

void run(Report& rep, const Setup& setup, std::uint32_t rate, double seconds) {
    EngineConfig cfg;
    cfg.instruments.resize(1);
    cfg.clients.resize(2);
    cfg.max_orders = 1U << 16;
    FlatEngine engine(cfg);

    std::string tmpl = (fs::temp_directory_path() / "titan-gw-XXXXXX").string();
    const fs::path dir = ::mkdtemp(tmpl.data());
    std::unique_ptr<persist::Journal> journal;
    if (setup.journal) {
        persist::JournalConfig jc;
        jc.dir = dir;
        jc.durability = setup.durability;
        jc.config_hash = engine.config_hash();
        journal = persist::Journal::create(jc, 1);
    }
    ServerConfig sc;
    sc.busy_poll = setup.busy;
    ExchangeServer server(engine, journal.get(), sc);
    server.start();
    OrderClient client(server.order_port());
    if (client.login(ClientId{0}) != LoginStatus::Ok) return;

    const auto total = static_cast<std::size_t>(rate * seconds);
    const std::size_t warmup = total / 10;
    const double interval = 1e9 / rate / ns_per_tick();  // in ticks
    std::vector<std::uint32_t> lat;
    lat.reserve(total);
    std::vector<std::uint64_t> due(total);
    const double cpu0 = cpu_seconds();
    const std::uint64_t start = ticks() + static_cast<std::uint64_t>(5e6 / ns_per_tick());

    // Reader on its own thread so that slow reads never delay the send schedule. The request is an
    // IOC that finds nothing: Accepted then Canceled, no state left behind.
    std::size_t answered = 0;
    std::thread reader([&] {
        prefer_performance_core();
        while (answered < total) {
            const auto r = client.report(5000);
            if (!r) return;
            if (r->kind != EventKind::Accepted) continue;
            const std::uint64_t now = ticks();
            const auto i = static_cast<std::size_t>(r->token);
            if (i >= warmup) lat.push_back(static_cast<std::uint32_t>(now - due[i]));
            ++answered;
        }
    });
    Command c;
    c.kind = CommandKind::New;
    c.side = Side::Buy;
    c.price = Price{1'000'000};
    c.qty = 1;
    c.tif = Tif::Ioc;
    for (std::size_t i = 0; i < total; ++i) {
        due[i] = start + static_cast<std::uint64_t>(static_cast<double>(i) * interval);
        c.token = i;
        while (ticks() < due[i]) cpu_relax();
        if (!client.send(c)) break;
    }
    reader.join();
    const double wall = static_cast<double>(ticks() - start) * ns_per_tick() * 1e-9;
    const double cpu = cpu_seconds() - cpu0;
    server.stop();
    std::error_code ec;
    fs::remove_all(dir, ec);

    Row row("gateway", "order to ack, open loop", setup.variant);
    row.num("offered_per_s", rate).num("achieved_per_s", static_cast<double>(answered) / wall);
    Percentiles p = percentiles(lat);
    row.latency("us_", {p.p50 / 1e3, p.p95 / 1e3, p.p99 / 1e3, p.p999 / 1e3, p.max / 1e3});
    row.num("cpu_cores", cpu / wall);
    rep.add(row);
}

// The same client and schedule against a thread that just echoes bytes. Whatever this costs is
// kernel, scheduler and measurement, not exchange.
void run_echo(Report& rep, std::uint32_t rate, double seconds) {
    const Fd listener = tcp_listen(0);
    const Fd client = tcp_connect(local_port(listener));
    Fd server;
    while (!(server = accept_nonblocking(listener))) cpu_relax();
    constexpr std::size_t kSize = 25;  // a new-order frame
    const auto total = static_cast<std::size_t>(rate * seconds);
    const std::size_t warmup = total / 10;
    std::thread echo([&] {
        prefer_performance_core();
        std::array<std::byte, kSize> b;
        while (read_exact(server.get(), b) && write_all(server.get(), b)) {
        }
    });
    std::vector<std::uint64_t> due(total);
    std::vector<std::uint32_t> lat;
    lat.reserve(total);
    std::thread reader([&] {
        prefer_performance_core();
        std::array<std::byte, kSize> b;
        for (std::size_t i = 0; i < total && read_exact(client.get(), b); ++i) {
            const std::uint64_t now = ticks();
            if (i >= warmup) lat.push_back(static_cast<std::uint32_t>(now - due[i]));
        }
    });
    const double interval = 1e9 / rate / ns_per_tick();
    const std::uint64_t start = ticks() + static_cast<std::uint64_t>(5e6 / ns_per_tick());
    const std::array<std::byte, kSize> msg{};
    for (std::size_t i = 0; i < total; ++i) {
        due[i] = start + static_cast<std::uint64_t>(static_cast<double>(i) * interval);
        while (ticks() < due[i]) cpu_relax();
        if (!write_all(client.get(), msg)) break;
    }
    reader.join();
    ::shutdown(client.get(), SHUT_RDWR);
    echo.join();
    Row row("gateway", "order to ack, open loop", "baseline: TCP echo, no exchange");
    row.num("offered_per_s", rate);
    const Percentiles p = percentiles(lat);
    row.latency("us_", {p.p50 / 1e3, p.p95 / 1e3, p.p99 / 1e3, p.p999 / 1e3, p.max / 1e3});
    rep.add(row);
}

}  // namespace

void bench_gateway(Report& rep) {
    const double secs = rep.options().quick ? 0.5 : 4.0;
    const Setup sleeping{"sleep when idle, no journal", false, false, persist::Durability::OsCache};
    const Setup busy{"busy poll, no journal", true, false, persist::Durability::OsCache};
    const Setup os{"sleep when idle, journal to os cache", false, true,
                   persist::Durability::OsCache};
    const Setup sync{"sleep when idle, journal fsync", false, true, persist::Durability::Fsync};
    const Setup full{"sleep when idle, journal full sync", false, true,
                     persist::Durability::FullSync};
    for (const std::uint32_t rate : {1'000U, 10'000U, 50'000U}) {
        run_echo(rep, rate, secs);
        run(rep, sleeping, rate, secs);
        run(rep, busy, rate, secs);
        run(rep, os, rate, secs);
    }
    for (const std::uint32_t rate : {100'000U, 200'000U}) run(rep, sleeping, rate, secs);
    run(rep, sync, 1'000, secs);
    run(rep, full, 1'000, secs);
}

}  // namespace titan::bench
