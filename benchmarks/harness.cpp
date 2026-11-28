#include "harness.hpp"

#include <sys/resource.h>
#include <sys/utsname.h>

#include <cstring>
#include <ctime>

#if defined(__APPLE__)
#include <mach/mach_time.h>
#include <pthread/qos.h>
#include <sys/sysctl.h>
#endif

#ifndef TITAN_CXX_FLAGS
#define TITAN_CXX_FLAGS "unknown"
#endif

namespace titan::bench {

#if defined(__APPLE__)
std::uint64_t ticks() noexcept {
    return mach_absolute_time();
}
double ns_per_tick() noexcept {
    static const double v = [] {
        mach_timebase_info_data_t tb;
        mach_timebase_info(&tb);
        return static_cast<double>(tb.numer) / tb.denom;
    }();
    return v;
}
void prefer_performance_core() noexcept {
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
}
#else
std::uint64_t ticks() noexcept {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ULL +
           static_cast<std::uint64_t>(ts.tv_nsec);
}
double ns_per_tick() noexcept {
    return 1.0;
}
void prefer_performance_core() noexcept {}
#endif

TimerInfo timer_info() {
    std::vector<std::uint32_t> d;
    std::uint64_t smallest = ~0ULL;
    for (int i = 0; i < 100'000; ++i) {
        const std::uint64_t a = ticks();
        std::uint64_t b = ticks();
        while (b == a) b = ticks();
        smallest = std::min(smallest, b - a);
    }
    const std::uint64_t t0 = ticks();
    for (int i = 0; i < 100'000; ++i) keep(ticks());
    const std::uint64_t t1 = ticks();
    return {static_cast<double>(smallest) * ns_per_tick(),
            static_cast<double>(t1 - t0) * ns_per_tick() / 100'000};
}

std::uint64_t peak_rss_bytes() noexcept {
    rusage u{};
    getrusage(RUSAGE_SELF, &u);
#if defined(__APPLE__)
    return static_cast<std::uint64_t>(u.ru_maxrss);
#else
    return static_cast<std::uint64_t>(u.ru_maxrss) * 1024;
#endif
}

double cpu_seconds() noexcept {
    rusage u{};
    getrusage(RUSAGE_SELF, &u);
    const auto s = [](const timeval& t) {
        return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_usec) * 1e-6;
    };
    return s(u.ru_utime) + s(u.ru_stime);
}

Percentiles percentiles(std::vector<std::uint32_t>& v, double per) {
    std::sort(v.begin(), v.end());
    const auto at = [&](double q) {
        if (v.empty()) return 0.0;
        const auto i = static_cast<std::size_t>(q * static_cast<double>(v.size() - 1));
        return v[i] * ns_per_tick() / per;
    };
    return {at(0.50), at(0.95), at(0.99), at(0.999), at(1.0)};
}

Row::Row(std::string group, std::string name, std::string variant) {
    text("group", group);
    text("name", name);
    text("variant", variant);
}
Row& Row::num(const char* key, double v) {
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.6g", v);
    fields_.emplace_back(key, buf);
    return *this;
}
Row& Row::text(const char* key, const std::string& v) {
    std::string q = "\"";
    for (const char c : v) {
        if (c == '"' || c == '\\') q += '\\';
        q += c;
    }
    fields_.emplace_back(key, q + "\"");
    return *this;
}
Row& Row::spread(const char* key, std::vector<double> v) {
    std::sort(v.begin(), v.end());
    num(key, v[v.size() / 2]);
    num((std::string(key) + "_min").c_str(), v.front());
    return num((std::string(key) + "_max").c_str(), v.back());
}
Row& Row::latency(const char* prefix, const Percentiles& p) {
    const std::string s(prefix);
    num((s + "p50").c_str(), p.p50);
    num((s + "p95").c_str(), p.p95);
    num((s + "p99").c_str(), p.p99);
    num((s + "p999").c_str(), p.p999);
    return num((s + "max").c_str(), p.max);
}
std::string Row::json() const {
    std::string s = "{";
    for (const auto& [k, v] : fields_) {
        if (s.size() > 1) s += ", ";
        s += "\"" + k + "\": " + v;
    }
    return s + "}";
}

namespace {
std::string hardware() {
#if defined(__APPLE__)
    char buf[128] = {};
    std::size_t n = sizeof buf;
    sysctlbyname("machdep.cpu.brand_string", buf, &n, nullptr, 0);
    return buf;
#else
    std::FILE* f = std::fopen("/proc/cpuinfo", "r");
    char line[256];
    std::string out = "unknown";
    while (f != nullptr && std::fgets(line, sizeof line, f) != nullptr) {
        if (std::strncmp(line, "model name", 10) == 0) {
            out = std::strchr(line, ':') + 2;
            out.pop_back();
            break;
        }
    }
    if (f != nullptr) std::fclose(f);
    return out;
#endif
}
std::string os_name() {
#if defined(__APPLE__)
    char buf[64] = {};
    std::size_t n = sizeof buf;
    sysctlbyname("kern.osproductversion", buf, &n, nullptr, 0);
    return std::string("macOS ") + buf;
#else
    utsname u{};
    uname(&u);
    return std::string(u.sysname) + " " + u.release;
#endif
}
}  // namespace

Report::Report(const Options& o) : opt_(o) {
    if (!o.json_path.empty()) out_ = std::fopen(o.json_path.c_str(), "w");
    const TimerInfo t = timer_info();
    Row r("env", "environment", "");
    r.text("cpu", hardware()).text("os", os_name()).text("compiler", __VERSION__);
    r.text("flags", TITAN_CXX_FLAGS);
    r.num("timer_resolution_ns", t.resolution_ns).num("timer_overhead_ns", t.overhead_ns);
    r.num("repetitions", o.repetitions);
    add(r);
}
Report::~Report() {
    if (out_ != nullptr) std::fclose(out_);
}
void Report::add(const Row& r) {
    const std::string s = r.json();
    std::printf("%s\n", s.c_str());
    std::fflush(stdout);
    if (out_ != nullptr) {
        std::fprintf(out_, "%s\n", s.c_str());
        std::fflush(out_);
    }
}
bool Report::wants(const char* group) const {
    return opt_.filter.empty() || opt_.filter.find(group) != std::string::npos;
}

}  // namespace titan::bench
