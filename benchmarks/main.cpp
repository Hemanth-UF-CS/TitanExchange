// titan_bench [--filter engine,index,itch,queue,journal,gateway] [--reps N] [--quick]
//             [--itch FILE] [--json FILE]
#include <cstdlib>
#include <cstring>

#include "harness.hpp"

using namespace titan::bench;

int main(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const bool more = i + 1 < argc;
        if (std::strcmp(argv[i], "--quick") == 0) {
            o.quick = true;
            o.repetitions = 3;
        } else if (std::strcmp(argv[i], "--filter") == 0 && more) {
            o.filter = argv[++i];
        } else if (std::strcmp(argv[i], "--reps") == 0 && more) {
            o.repetitions = std::max(1, std::atoi(argv[++i]));
        } else if (std::strcmp(argv[i], "--itch") == 0 && more) {
            o.itch_file = argv[++i];
        } else if (std::strcmp(argv[i], "--json") == 0 && more) {
            o.json_path = argv[++i];
        } else {
            std::fprintf(stderr, "unknown option %s\n", argv[i]);
            return 2;
        }
    }
#ifndef NDEBUG
    std::fprintf(stderr, "warning: assertions are enabled, numbers are not representative\n");
#endif
    prefer_performance_core();
    Report r(o);
    if (r.wants("engine")) bench_engine(r);
    if (r.wants("index")) bench_index(r);
    if (r.wants("itch")) bench_itch(r);
    if (r.wants("queue")) bench_queue(r);
    if (r.wants("journal")) bench_journal(r);
    if (r.wants("gateway")) bench_gateway(r);
    Row end("env", "process", "");
    end.num("peak_rss_mib", static_cast<double>(peak_rss_bytes()) / 1048576.0);
    r.add(end);
    return 0;
}
