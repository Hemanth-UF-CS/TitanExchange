#include <fcntl.h>
#include <unistd.h>

#include "alloc_hook.hpp"
#include "harness.hpp"
#include "titan/marketdata/itch/book_builder.hpp"
#include "titan/marketdata/itch/framing.hpp"
#include "titan/marketdata/itch/generator.hpp"
#include "titan/marketdata/itch/reference_builder.hpp"

namespace titan::bench {

using namespace titan::itch;

namespace {

// Touches every decoded field once.
struct SumFields {
    std::uint64_t acc{0};
    struct Add {
        std::uint64_t& acc;
        template <std::unsigned_integral T>
        void operator()(std::size_t, const T& v) const noexcept {
            acc += v;
        }
        void operator()(std::size_t, char c) const noexcept {
            acc += static_cast<unsigned char>(c);
        }
        template <std::size_t N>
        void operator()(std::size_t, const std::array<char, N>& a) const noexcept {
            acc += static_cast<unsigned char>(a[0]) + static_cast<unsigned char>(a[N - 1]);
        }
    };
    template <class M>
    void on(const M& m) noexcept {
        M copy = m;
        copy.visit(Add{acc});
        acc += m.h.timestamp;
    }
};

struct Feed {
    std::string name;
    std::vector<std::byte> data;
    std::uint64_t messages{0};
};

template <class Handler>
std::uint64_t pass(const Feed& f, Handler& h) {
    FrameView frames(f.data);
    std::span<const std::byte> msg;
    std::uint64_t n = 0;
    while (frames.next(msg) == FrameStatus::Message) {
        decode(msg, h);
        ++n;
    }
    return n;
}

template <class Make>
void throughput(Report& rep, const char* what, const char* variant, const Feed& f, Make&& make) {
    std::vector<double> rate;
    std::uint64_t allocs = 0;
    const int reps = rep.options().repetitions;
    for (int r = -1; r < reps; ++r) {
        auto h = make();
        const std::uint64_t a0 = test::allocations();
        const std::uint64_t t0 = ticks();
        const std::uint64_t n = pass(f, *h);
        const double s = static_cast<double>(ticks() - t0) * ns_per_tick() * 1e-9;
        allocs = test::allocations() - a0;
        keep(*h);
        if (r >= 0) rate.push_back(static_cast<double>(n) / s / 1e6);
    }
    Row row("itch", what, variant);
    row.text("feed", f.name).spread("mmsg", rate).num("messages", static_cast<double>(f.messages));
    row.num("allocations", static_cast<double>(allocs));
    rep.add(row);
}

// Per-message service time including decode. Each sample is one clock interval, so values are
// multiples of the timer tick; only the tail carries information below ~100 ns.
void latency(Report& rep, const Feed& f) {
    std::vector<std::uint32_t> v;
    v.reserve(f.messages * 3);
    for (int r = 0; r < 4; ++r) {
        BookBuilder b;
        FrameView frames(f.data);
        std::span<const std::byte> msg;
        std::uint64_t t0 = ticks();
        while (frames.next(msg) == FrameStatus::Message) {
            decode(msg, b);
            const std::uint64_t t1 = ticks();
            if (r > 0) v.push_back(static_cast<std::uint32_t>(t1 - t0));
            t0 = t1;
        }
        keep(b.open_orders());
    }
    rep.add(Row("itch", "rebuild, per message", "flat")
                .text("feed", f.name)
                .latency("op_", percentiles(v)));
}

}  // namespace

void bench_itch(Report& rep) {
    std::vector<Feed> feeds;
    {
        Feed f;
        f.name = "synthetic";
        GeneratorConfig cfg;
        cfg.messages = rep.options().quick ? 200'000 : 1'000'000;
        cfg.symbols = 64;
        Generator g(cfg);
        while (g.step(f.data)) {
        }
        f.messages = g.emitted();
        feeds.push_back(std::move(f));
    }
    if (!rep.options().itch_file.empty()) {
        // First part of a real file, whole frames only, held in memory so that disk is not timed.
        Feed f;
        f.name = "real prefix";
        const int fd = ::open(rep.options().itch_file.c_str(), O_RDONLY);
        if (fd >= 0) {
            FrameReader reader(fd);
            std::span<const std::byte> msg;
            while (f.messages < 4'000'000 && reader.next(msg) == FrameStatus::Message) {
                const std::size_t at = f.data.size();
                f.data.resize(at + 2 + msg.size());
                store_be(f.data.data() + at, static_cast<std::uint16_t>(msg.size()));
                std::memcpy(f.data.data() + at + 2, msg.data(), msg.size());
                ++f.messages;
            }
            ::close(fd);
            feeds.push_back(std::move(f));
        }
    }
    for (const Feed& f : feeds) {
        throughput(rep, "decode only", "all fields read", f,
                   [] { return std::make_unique<SumFields>(); });
        throughput(rep, "decode + rebuild", "std::map reference", f,
                   [] { return std::make_unique<ReferenceBuilder>(); });
        throughput(rep, "decode + rebuild", "flat", f,
                   [] { return std::make_unique<BookBuilder>(); });
        latency(rep, f);
    }
}

}  // namespace titan::bench
