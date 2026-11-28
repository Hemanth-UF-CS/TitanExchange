// Stand-in for libFuzzer on toolchains that do not ship it (Apple Clang). Runs corpus files, then
// a fixed number of seeded random mutations of them. No coverage feedback.
//   fuzz_x [--runs N] [--seed N] FILES...
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

#include "driver.hpp"
#include "titan/core/rng.hpp"

int main(int argc, char** argv) {
    std::uint64_t runs = 20'000;
    std::uint64_t seed = 1;
    std::vector<std::vector<std::uint8_t>> corpus{{}};
    const auto load = [&](const std::filesystem::path& p) {
        std::ifstream f(p, std::ios::binary);
        corpus.emplace_back(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    };
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--runs") == 0 && i + 1 < argc) {
            runs = std::strtoull(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            seed = std::strtoull(argv[++i], nullptr, 10);
        } else if (std::filesystem::is_directory(argv[i])) {
            for (const auto& e : std::filesystem::directory_iterator(argv[i])) load(e.path());
        } else {
            load(argv[i]);
        }
    }
    for (const auto& c : corpus) LLVMFuzzerTestOneInput(c.data(), c.size());
    titan::Rng rng(seed);
    for (std::uint64_t r = 0; r < runs; ++r) {
        auto d = corpus[rng.below(static_cast<std::uint32_t>(corpus.size()))];
        const std::uint32_t edits = 1 + rng.below(8);
        for (std::uint32_t e = 0; e < edits; ++e) {
            const auto n = static_cast<std::uint32_t>(d.size());
            switch (rng.below(4)) {
                case 0:
                    if (n != 0) d[rng.below(n)] = static_cast<std::uint8_t>(rng.next());
                    break;
                case 1:
                    if (n != 0) d[rng.below(n)] ^= static_cast<std::uint8_t>(1U << rng.below(8));
                    break;
                case 2:
                    d.insert(d.begin() + (n != 0 ? rng.below(n) : 0),
                             static_cast<std::uint8_t>(rng.next()));
                    break;
                default:
                    if (n != 0) d.resize(rng.below(n));
                    break;
            }
        }
        // Exact-size heap copy so that a one-byte overread is an ASan report.
        const std::vector<std::uint8_t> input(d);
        LLVMFuzzerTestOneInput(input.data(), input.size());
    }
    std::printf("%llu runs, %zu seeds\n", static_cast<unsigned long long>(runs), corpus.size());
    return 0;
}
