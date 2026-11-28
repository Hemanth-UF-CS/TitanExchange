#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <vector>

namespace titan::persist {

// How far a commit pushes the data before it returns.
enum class Durability : std::uint8_t {
    Buffered,  // stays in this process until the buffer fills. Lost if the process dies.
    OsCache,   // write(2). Survives a process crash, not a power cut.
    Fsync,     // fsync(2). On macOS this does not flush the drive's own cache.
    FullSync,  // F_FULLFSYNC on macOS, fdatasync elsewhere. Survives a power cut if the drive
               // obeys.
};

// Lets crash tests stop a write part way through. Counts bytes handed to write(2) process-wide;
// when the budget is used up the process kills itself with SIGKILL mid-write.
struct FailPoint {
    static void kill_after_bytes(std::uint64_t n) noexcept;
};

// Thin RAII wrapper around an append-only file descriptor.
class AppendFile {
  public:
    AppendFile() = default;
    AppendFile(AppendFile&& o) noexcept;
    AppendFile& operator=(AppendFile&& o) noexcept;
    AppendFile(const AppendFile&) = delete;
    AppendFile& operator=(const AppendFile&) = delete;
    ~AppendFile();

    // Creates the file; fails if it exists.
    static std::optional<AppendFile> create(const std::filesystem::path& p);
    static std::optional<AppendFile> open_at(const std::filesystem::path& p, std::uint64_t size);
    [[nodiscard]] bool write(std::span<const std::byte> data) noexcept;
    [[nodiscard]] bool sync(Durability d) noexcept;
    [[nodiscard]] bool is_open() const noexcept { return fd_ >= 0; }
    void close() noexcept;

  private:
    int fd_{-1};
};

std::optional<std::vector<std::byte>> read_file(const std::filesystem::path& p);
// Makes a create or rename inside `dir` durable.
bool sync_directory(const std::filesystem::path& dir) noexcept;
// temp file + sync + rename + directory sync.
bool write_atomically(const std::filesystem::path& p, std::span<const std::byte> data,
                      Durability d);

}  // namespace titan::persist
