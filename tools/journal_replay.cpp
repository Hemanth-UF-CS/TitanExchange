// Rebuilds state from a journal directory with both engines and checks that they agree.
//   journal_replay DIR
#include <cstdio>

#include "exchange_config.hpp"
#include "titan/persistence/recovery.hpp"

using namespace titan;

namespace {
template <class Engine>
std::unique_ptr<Engine> load(const char* dir, const EngineConfig& cfg) {
    persist::RecoveryInfo info;
    auto e = persist::recover<Engine>(
        dir, [&] { return std::make_unique<Engine>(cfg); }, info);
    if (!e) std::fprintf(stderr, "%s\n", info.detail.c_str());
    return e;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: journal_replay DIR\n");
        return 2;
    }
    const EngineConfig cfg = demo_config();
    const auto flat = load<FlatEngine>(argv[1], cfg);
    const auto ref = load<ReferenceEngine>(argv[1], cfg);
    if (!flat || !ref) return 1;
    std::printf("commands %llu  open orders %u\n",
                static_cast<unsigned long long>(flat->command_seq()), flat->open_orders());
    std::printf("flat      %016llx\nreference %016llx\n",
                static_cast<unsigned long long>(flat->state_hash()),
                static_cast<unsigned long long>(ref->state_hash()));
    return flat->state_hash() == ref->state_hash() ? 0 : 1;
}
