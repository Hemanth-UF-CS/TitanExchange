#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace titan::bench {

// Raw monotonic counter. On Apple Silicon one tick is 125/3 ns, so anything shorter than about
// 42 ns is invisible to a single reading; see docs/benchmark-methodology.md.
std::uint64_t ticks() noexcept;
double ns_per_tick() noexcept;
// Smallest non-zero difference and median cost of back-to-back readings, in nanoseconds.
struct TimerInfo {
    double resolution_ns;
    double overhead_ns;
};
TimerInfo timer_info();

// Asks the scheduler to keep this thread on performance cores. macOS has no pinning.
void prefer_performance_core() noexcept;

std::uint64_t peak_rss_bytes() noexcept;
double cpu_seconds() noexcept;

// Keeps the optimizer from deleting a computation.
template <class T>
inline void keep(const T& v) noexcept {
    __asm__ __volatile__("" : : "r,m"(v) : "memory");
}

struct Percentiles {
    double p50, p95, p99, p999, max;
};
// Sorts in place. Values are in ticks; results in nanoseconds divided by `per`.
Percentiles percentiles(std::vector<std::uint32_t>& samples, double per = 1.0);

struct Options {
    std::string filter;
    std::string itch_file;
    std::string json_path;
    int repetitions{7};
    bool quick{false};
};

// One line of the report. Numeric fields are added by name, so each benchmark reports what it
// actually measured and nothing else.
class Row {
  public:
    Row(std::string group, std::string name, std::string variant);
    Row& num(const char* key, double v);
    Row& text(const char* key, const std::string& v);
    // Adds <key> (median), <key>_min and <key>_max over repetitions.
    Row& spread(const char* key, std::vector<double> v);
    Row& latency(const char* prefix, const Percentiles& p);
    [[nodiscard]] std::string json() const;

  private:
    std::vector<std::pair<std::string, std::string>> fields_;
};

class Report {
  public:
    explicit Report(const Options& o);
    ~Report();
    Report(const Report&) = delete;
    Report& operator=(const Report&) = delete;
    void add(const Row& r);
    [[nodiscard]] const Options& options() const { return opt_; }
    [[nodiscard]] bool wants(const char* group) const;

  private:
    Options opt_;
    std::FILE* out_{nullptr};
};

void bench_engine(Report&);
void bench_index(Report&);
void bench_itch(Report&);
void bench_queue(Report&);
void bench_journal(Report&);
void bench_gateway(Report&);

}  // namespace titan::bench
