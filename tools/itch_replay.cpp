// Rebuilds books from a BinaryFILE ITCH stream and prints a summary.
//   itch_replay [--reference] [--crossed] [--top N] [--limit N] [--max-orders N] FILE|-
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "titan/marketdata/itch/book_builder.hpp"
#include "titan/marketdata/itch/framing.hpp"
#include "titan/marketdata/itch/reference_builder.hpp"

using namespace titan;
using namespace titan::itch;
using ull = unsigned long long;

namespace {

struct Counts {
    std::array<std::uint64_t, 256> by_type{};
    std::uint64_t messages{0};
    std::uint64_t rejected{0};
};

template <class Builder>
FrameStatus run(int fd, Builder& b, Counts& c, std::uint64_t limit) {
    FrameReader reader(fd);
    std::span<const std::byte> msg;
    while (c.messages < limit) {
        const FrameStatus s = reader.next(msg);
        if (s != FrameStatus::Message) return s;
        ++c.messages;
        ++c.by_type[static_cast<unsigned char>(msg[0])];
        c.rejected += decode(msg, b) != DecodeStatus::Ok;
    }
    return FrameStatus::End;
}

void print_anomalies(const Anomalies& a) {
    std::printf(
        "anomalies        %llu (unknown order %llu, duplicate ref %llu, zero shares %llu, zero "
        "price %llu, over-reduction %llu, locate mismatch %llu, time regression %llu, capacity "
        "%llu)\n",
        static_cast<ull>(a.total()), static_cast<ull>(a.unknown_order),
        static_cast<ull>(a.duplicate_ref), static_cast<ull>(a.zero_shares),
        static_cast<ull>(a.zero_price), static_cast<ull>(a.over_reduction),
        static_cast<ull>(a.locate_mismatch), static_cast<ull>(a.time_regression),
        static_cast<ull>(a.capacity));
}

const char* name(FrameStatus s) {
    switch (s) {
        case FrameStatus::End:
            return "end of input";
        case FrameStatus::EndOfSession:
            return "end of session";
        case FrameStatus::Truncated:
            return "TRUNCATED inside a message";
        case FrameStatus::IoError:
            return "I/O ERROR";
        case FrameStatus::Message:
            break;
    }
    return "?";
}

}  // namespace

int main(int argc, char** argv) {
    bool reference = false;
    bool crossed = false;
    std::size_t top = 0;
    std::uint64_t limit = ~0ULL;
    BookBuilder::Config cfg;
    const char* path = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--reference") == 0) {
            reference = true;
        } else if (std::strcmp(argv[i], "--crossed") == 0) {
            crossed = true;
        } else if (std::strcmp(argv[i], "--top") == 0 && i + 1 < argc) {
            top = std::strtoul(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--limit") == 0 && i + 1 < argc) {
            limit = std::strtoull(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--max-orders") == 0 && i + 1 < argc) {
            cfg.max_orders = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else {
            path = argv[i];
        }
    }
    if (path == nullptr) {
        std::fprintf(stderr, "usage: itch_replay [--reference] [--top N] [--limit N] FILE|-\n");
        return 2;
    }
    const int fd = std::strcmp(path, "-") == 0 ? STDIN_FILENO : ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        std::perror(path);
        return 1;
    }

    Counts counts;
    BookBuilder builder(cfg);
    ReferenceBuilder ref;
    const auto t0 = std::chrono::steady_clock::now();
    const FrameStatus end =
        reference ? run(fd, ref, counts, limit) : run(fd, builder, counts, limit);
    const double secs =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    std::printf("messages         %llu in %.3f s (%.2f M/s, includes reading the input)\n",
                static_cast<ull>(counts.messages), secs,
                static_cast<double>(counts.messages) / secs / 1e6);
    std::printf("stopped at       %s\n", name(end));
    std::printf("undecodable      %llu\n", static_cast<ull>(counts.rejected));
    std::printf("by type         ");
    for (int t = 0; t < 256; ++t) {
        if (counts.by_type[static_cast<std::size_t>(t)] != 0) {
            std::printf(" %c=%llu", t,
                        static_cast<ull>(counts.by_type[static_cast<std::size_t>(t)]));
        }
    }
    std::printf("\n");
    if (reference) {
        print_anomalies(ref.feed().anomalies);
        std::printf("open orders      %zu\n", ref.open_orders());
        std::printf("digest           %016llx\n", static_cast<ull>(ref.digest()));
    } else {
        print_anomalies(builder.feed().anomalies);
        std::printf("open orders      %u (peak %u)\n", builder.open_orders(),
                    builder.peak_orders());
        std::printf("books            %zu, crossed %zu, ladder re-centres %llu\n",
                    builder.active_books(), builder.crossed_books(),
                    static_cast<ull>(builder.rebases()));
        std::printf("book memory      %.1f MiB\n",
                    static_cast<double>(builder.bytes()) / 1048576.0);
        std::printf("digest           %016llx\n", static_cast<ull>(builder.digest()));
    }
    if (!reference && crossed) {
        for (std::size_t i = 1; i < BookBuilder::kLocates; ++i) {
            const auto l = static_cast<std::uint16_t>(i);
            const auto bid = builder.best(l, Side::Buy);
            const auto ask = builder.best(l, Side::Sell);
            if (!bid || !ask || bid->price < ask->price) continue;
            const auto& st = builder.stats(l);
            std::printf("crossed: %.8s state %c bid %.4f ask %.4f\n", st.stock.data(),
                        st.trading_state, bid->price.v / 1e4, ask->price.v / 1e4);
        }
    }
    if (top > 0 && !reference) {
        std::vector<std::uint16_t> order;
        for (std::size_t l = 1; l < BookBuilder::kLocates; ++l) {
            order.push_back(static_cast<std::uint16_t>(l));
        }
        std::stable_sort(order.begin(), order.end(), [&](std::uint16_t a, std::uint16_t b) {
            return builder.stats(a).volume > builder.stats(b).volume;
        });
        order.resize(std::min(order.size(), top));
        for (const std::uint16_t l : order) {
            const auto bid = builder.best(l, Side::Buy);
            const auto ask = builder.best(l, Side::Sell);
            const auto& st = builder.stats(l);
            std::printf("%-8.8s volume %-10llu bid %.4f x %llu  ask %.4f x %llu\n", st.stock.data(),
                        static_cast<ull>(st.volume), bid ? bid->price.v / 1e4 : 0.0,
                        static_cast<ull>(bid ? bid->qty : 0), ask ? ask->price.v / 1e4 : 0.0,
                        static_cast<ull>(ask ? ask->qty : 0));
        }
    }
    return end == FrameStatus::IoError ? 1 : 0;
}
