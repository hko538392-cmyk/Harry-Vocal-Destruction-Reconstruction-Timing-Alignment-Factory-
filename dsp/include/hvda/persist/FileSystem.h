#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

namespace hvda
{
/// Fast: fsync(). Full: also asks the drive to flush its cache (F_FULLFSYNC on macOS; fsync elsewhere).
enum class SyncMode
{
    Fast,
    Full
};

/// The few filesystem operations the session mirror needs, split out so tests can inject faults and
/// record call order. All mutating calls throw std::runtime_error on failure.
/// (C++17: no std::span, so writeFile takes a vector.)
class FileSystem
{
public:
    virtual ~FileSystem() = default;
    /// Creates parent directories as needed, then creates/truncates `p` and writes all bytes.
    virtual void writeFile(const std::filesystem::path& p, const std::vector<uint8_t>& bytes) = 0;
    virtual void fsyncFile(const std::filesystem::path& p, SyncMode mode) = 0;
    /// Atomic replace of `to` by `from` (POSIX rename).
    virtual void rename(const std::filesystem::path& from, const std::filesystem::path& to) = 0;
    virtual void fsyncDir(const std::filesystem::path& dir, SyncMode mode) = 0;
    /// Best effort: removes `p` if present, never throws.
    virtual void remove(const std::filesystem::path& p) noexcept = 0;
    /// nullopt if the file does not exist or cannot be read.
    virtual std::optional<std::vector<uint8_t>> read(const std::filesystem::path& p) = 0;
};

/// POSIX implementation (open/write/fsync/rename; fsync on a directory fd).
///
/// Durability: on macOS plain fsync() only pushes data to the drive, which may keep it in its volatile
/// cache across a power loss. SyncMode::Full uses fcntl(F_FULLFSYNC), which asks the drive to flush
/// (falling back to fsync() where unsupported); it is slow (tens of ms). The mirror uses Fast for its
/// periodic tick() writes and Full for flushNow() (session end). A host crash (SIGKILL) needs only the
/// data to reach the kernel, which write()+rename() already give.
class PosixFileSystem : public FileSystem
{
public:
        void writeFile(const std::filesystem::path& p, const std::vector<uint8_t>& bytes) override;
    void fsyncFile(const std::filesystem::path& p, SyncMode mode) override;
    void rename(const std::filesystem::path& from, const std::filesystem::path& to) override;
    void fsyncDir(const std::filesystem::path& dir, SyncMode mode) override;
    void remove(const std::filesystem::path& p) noexcept override;
    std::optional<std::vector<uint8_t>> read(const std::filesystem::path& p) override;

private:
    void syncPath(const std::filesystem::path& p, bool dir, SyncMode mode);
};
} // namespace hvda
