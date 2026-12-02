#include <hvda/persist/FileSystem.h>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <string>
#include <unistd.h>

namespace hvda
{
namespace
{
[[noreturn]] void fail(const char* what, const std::filesystem::path& p)
{
    throw std::runtime_error(std::string(what) + " failed for " + p.string() + ": " + std::strerror(errno));
}

struct Fd
{
    int fd;
    explicit Fd(int f) : fd(f) {}
    ~Fd() { if (fd >= 0) ::close(fd); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
};
} // namespace

void PosixFileSystem::writeFile(const std::filesystem::path& p, const std::vector<uint8_t>& bytes)
{
    std::error_code ec;
    if (p.has_parent_path())
        std::filesystem::create_directories(p.parent_path(), ec);
    if (ec)
        throw std::runtime_error("create_directories failed for " + p.parent_path().string() + ": " + ec.message());
    Fd f(::open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644));
    if (f.fd < 0)
        fail("open", p);
    const uint8_t* d = bytes.data();
    size_t left = bytes.size();
    while (left > 0)
    {
        const ssize_t n = ::write(f.fd, d, left);
        if (n < 0)
        {
            if (errno == EINTR)
                continue;
            fail("write", p);
        }
        d += n;
        left -= static_cast<size_t>(n);
    }
}

void PosixFileSystem::syncPath(const std::filesystem::path& p, bool dir, SyncMode mode)
{
    Fd f(::open(p.c_str(), O_RDONLY | (dir ? O_DIRECTORY : 0)));
    if (f.fd < 0)
        fail("open (for fsync)", p);
#ifdef F_FULLFSYNC
    if (mode == SyncMode::Full && ::fcntl(f.fd, F_FULLFSYNC) == 0)
        return;
    // F_FULLFSYNC unsupported on this filesystem (e.g. some network/FUSE mounts): fall through to fsync.
#endif
    if (::fsync(f.fd) != 0)
        fail("fsync", p);
}

void PosixFileSystem::fsyncFile(const std::filesystem::path& p, SyncMode mode) { syncPath(p, false, mode); }
void PosixFileSystem::fsyncDir(const std::filesystem::path& dir, SyncMode mode) { syncPath(dir, true, mode); }
void PosixFileSystem::remove(const std::filesystem::path& p) noexcept { ::unlink(p.c_str()); }

void PosixFileSystem::rename(const std::filesystem::path& from, const std::filesystem::path& to)
{
    if (::rename(from.c_str(), to.c_str()) != 0)
        fail("rename", from);
}

std::optional<std::vector<uint8_t>> PosixFileSystem::read(const std::filesystem::path& p)
{
    Fd f(::open(p.c_str(), O_RDONLY));
    if (f.fd < 0)
        return std::nullopt;
    std::vector<uint8_t> out;
    uint8_t buf[65536];
    for (;;)
    {
        const ssize_t n = ::read(f.fd, buf, sizeof buf);
        if (n < 0)
        {
            if (errno == EINTR)
                continue;
            return std::nullopt;
        }
        if (n == 0)
            break;
        out.insert(out.end(), buf, buf + n);
    }
    return out;
}
} // namespace hvda
