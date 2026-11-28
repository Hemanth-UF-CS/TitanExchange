#include "titan/persistence/file.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <utility>

namespace titan::persist {

namespace {
std::atomic<std::uint64_t> g_kill_budget{~0ULL};

// write(2), or a partial write followed by SIGKILL if the fail point has been reached.
ssize_t checked_write(int fd, const std::byte* p, std::size_t n) {
    const std::uint64_t budget = g_kill_budget.load(std::memory_order_relaxed);
    if (budget != ~0ULL) {
        if (n >= budget) {
            [[maybe_unused]] const ssize_t ignored = ::write(fd, p, budget);
            ::kill(::getpid(), SIGKILL);
        }
        g_kill_budget.fetch_sub(n, std::memory_order_relaxed);
    }
    return ::write(fd, p, n);
}
}  // namespace

void FailPoint::kill_after_bytes(std::uint64_t n) noexcept {
    g_kill_budget.store(n);
}

AppendFile::AppendFile(AppendFile&& o) noexcept : fd_(std::exchange(o.fd_, -1)) {}
AppendFile& AppendFile::operator=(AppendFile&& o) noexcept {
    if (this != &o) {
        close();
        fd_ = std::exchange(o.fd_, -1);
    }
    return *this;
}
AppendFile::~AppendFile() {
    close();
}
void AppendFile::close() noexcept {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
}

std::optional<AppendFile> AppendFile::create(const std::filesystem::path& p) {
    AppendFile f;
    f.fd_ = ::open(p.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_APPEND | O_CLOEXEC, 0644);
    if (f.fd_ < 0) return std::nullopt;
    return f;
}

std::optional<AppendFile> AppendFile::open_at(const std::filesystem::path& p, std::uint64_t size) {
    AppendFile f;
    f.fd_ = ::open(p.c_str(), O_WRONLY | O_APPEND | O_CLOEXEC);
    if (f.fd_ < 0) return std::nullopt;
    if (::ftruncate(f.fd_, static_cast<off_t>(size)) < 0) return std::nullopt;
    return f;
}

bool AppendFile::write(std::span<const std::byte> data) noexcept {
    while (!data.empty()) {
        const ssize_t n = checked_write(fd_, data.data(), data.size());
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        data = data.subspan(static_cast<std::size_t>(n));
    }
    return true;
}

bool AppendFile::sync(Durability d) noexcept {
    switch (d) {
        case Durability::Buffered:
        case Durability::OsCache:
            return true;
        case Durability::Fsync:
            return ::fsync(fd_) == 0;
        case Durability::FullSync:
#ifdef F_FULLFSYNC
            // Not every file system supports it; fall back rather than fail.
            return ::fcntl(fd_, F_FULLFSYNC) == 0 || ::fsync(fd_) == 0;
#else
            return ::fdatasync(fd_) == 0;
#endif
    }
    return false;
}

std::optional<std::vector<std::byte>> read_file(const std::filesystem::path& p) {
    const int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return std::nullopt;
    struct stat st{};
    std::optional<std::vector<std::byte>> out;
    if (::fstat(fd, &st) == 0) {
        std::vector<std::byte> data(static_cast<std::size_t>(st.st_size));
        std::size_t pos = 0;
        while (pos < data.size()) {
            const ssize_t n = ::read(fd, data.data() + pos, data.size() - pos);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            pos += static_cast<std::size_t>(n);
        }
        if (pos == data.size()) out = std::move(data);
    }
    ::close(fd);
    return out;
}

bool sync_directory(const std::filesystem::path& dir) noexcept {
    const int fd = ::open(dir.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const bool ok = ::fsync(fd) == 0;
    ::close(fd);
    return ok;
}

bool write_atomically(const std::filesystem::path& p, std::span<const std::byte> data,
                      Durability d) {
    std::filesystem::path tmp = p;
    tmp += ".tmp";
    std::error_code ec;
    std::filesystem::remove(tmp, ec);
    auto f = AppendFile::create(tmp);
    // A snapshot that may replace journal segments has to be at least as durable as they are.
    if (!f || !f->write(data) || !f->sync(std::max(d, Durability::Fsync))) return false;
    f->close();
    std::filesystem::rename(tmp, p, ec);
    return !ec && sync_directory(p.parent_path());
}

}  // namespace titan::persist
