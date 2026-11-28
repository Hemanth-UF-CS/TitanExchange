// Writes a synthetic ITCH 5.0 file to stdout or a path.
//   itch_gen [--seed N] [--messages N] [--symbols N] [--out FILE]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "titan/marketdata/itch/generator.hpp"

int main(int argc, char** argv) {
    titan::itch::GeneratorConfig cfg;
    std::FILE* out = stdout;
    for (int i = 1; i + 1 < argc; i += 2) {
        const char* v = argv[i + 1];
        if (std::strcmp(argv[i], "--seed") == 0) {
            cfg.seed = std::strtoull(v, nullptr, 10);
        } else if (std::strcmp(argv[i], "--messages") == 0) {
            cfg.messages = std::strtoull(v, nullptr, 10);
        } else if (std::strcmp(argv[i], "--symbols") == 0) {
            cfg.symbols = static_cast<std::uint16_t>(std::strtoul(v, nullptr, 10));
        } else if (std::strcmp(argv[i], "--out") == 0) {
            out = std::fopen(v, "wb");
        } else {
            std::fprintf(stderr, "unknown option %s\n", argv[i]);
            return 2;
        }
    }
    if (out == nullptr || cfg.symbols == 0) {
        std::fprintf(stderr, "bad --out or --symbols\n");
        return 2;
    }
    titan::itch::Generator gen(cfg);
    std::vector<std::byte> buf;
    bool more = true;
    while (more) {
        more = gen.step(buf);
        if (buf.size() > 1U << 16 || !more) {
            if (std::fwrite(buf.data(), 1, buf.size(), out) != buf.size()) {
                std::perror("write");
                return 1;
            }
            buf.clear();
        }
    }
    if (std::fflush(out) != 0) return 1;
    std::fprintf(stderr, "%llu messages\n", static_cast<unsigned long long>(gen.emitted()));
    return 0;
}
