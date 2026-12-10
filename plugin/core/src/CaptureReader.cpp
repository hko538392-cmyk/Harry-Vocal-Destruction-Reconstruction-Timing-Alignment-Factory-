#include <hvda/plugin/CaptureReader.h>

#include <hvda/plugin/CaptureStore.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace hvda::plugin
{
namespace
{
constexpr int64_t kHeaderBytes = 44; // CaptureStore's fixed header
constexpr int64_t kMaxFrames = int64_t{1} << 27;

uint32_t le32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
uint32_t le16(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8);
}

bool preadAll(int fd, void* dst, size_t n, int64_t off)
{
    auto* p = static_cast<uint8_t*>(dst);
    size_t done = 0;
    while (done < n)
    {
        const ssize_t r = ::pread(fd, p + done, n - done, static_cast<off_t>(off + static_cast<int64_t>(done)));
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (r == 0)
            return false;
        done += static_cast<size_t>(r);
    }
    return true;
}
} // namespace

CaptureRead readCaptureMono(const std::filesystem::path& path, int64_t start, int64_t n, std::vector<float>& out, const std::filesystem::path& root)
{
    CaptureRead r;
    out.clear();
    if (n < 0 || n > kMaxFrames || start < 0)
    {
        r.error = "bad range";
        return r;
    }
    if (path.filename().string() != CaptureStore::kFileName || !path.is_absolute())
    {
        r.error = "unexpected capture path";
        return r;
    }
    if (!root.empty())
    {
        std::error_code ec;
        const auto dir = std::filesystem::canonical(path.parent_path(), ec);
        const auto top = ec ? std::filesystem::path() : std::filesystem::canonical(root, ec);
        const auto rel = ec ? std::filesystem::path() : dir.lexically_relative(top);
        if (ec || rel.empty() || *rel.begin() == "..")
        {
            r.error = "the capture is outside the captures folder";
            return r;
        }
    }
    // no flock: never disturbs the writer. O_NOFOLLOW: a link named capture.wav is not followed.
    const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
    {
        r.error = std::string("open: ") + std::strerror(errno);
        return r;
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
    {
        r.error = "not a regular file";
        ::close(fd);
        return r;
    }
    uint8_t h[kHeaderBytes];
    if (st.st_size < kHeaderBytes || !preadAll(fd, h, sizeof h, 0))
    {
        r.error = "file too short";
        ::close(fd);
        return r;
    }
    if (std::memcmp(h, "RIFF", 4) != 0 || std::memcmp(h + 8, "WAVE", 4) != 0 || std::memcmp(h + 12, "fmt ", 4) != 0 || le32(h + 16) != 16
        || le16(h + 20) != 3 || le16(h + 34) != 32 || std::memcmp(h + 36, "data", 4) != 0)
    {
        r.error = "not a capture WAV";
        ::close(fd);
        return r;
    }
    const int ch = static_cast<int>(le16(h + 22));
    const double sr = static_cast<double>(le32(h + 24));
    if (ch < 1 || ch > CaptureStore::kMaxChannels || sr < 8000.0 || sr > 384000.0)
    {
        r.error = "unsupported capture format";
        ::close(fd);
        return r;
    }
    r.sampleRate = sr;
    r.channels = ch;
    const int64_t avail = static_cast<int64_t>(st.st_size) - kHeaderBytes;
    const int64_t declared = static_cast<int64_t>(le32(h + 40));
    r.fileFrames = std::min(avail, declared) / (4 * ch);
    out.assign(static_cast<size_t>(n), 0.0f);
    const int64_t last = std::min(start + n, r.fileFrames);
    std::vector<float> chunk;
    for (int64_t pos = start; pos < last;)
    {
        const int64_t m = std::min<int64_t>(last - pos, int64_t{1} << 16);
        chunk.resize(static_cast<size_t>(m * ch));
        if (!preadAll(fd, chunk.data(), chunk.size() * sizeof(float), kHeaderBytes + pos * ch * 4))
        {
            r.error = "short read (the capture is being written)";
            ::close(fd);
            return r;
        }
        const float g = 1.0f / static_cast<float>(ch);
        for (int64_t i = 0; i < m; ++i)
        {
            float s = 0.0f;
            for (int c = 0; c < ch; ++c)
            {
                const float v = chunk[static_cast<size_t>(i * ch + c)];
                s += std::isfinite(v) ? v : 0.0f;
            }
            out[static_cast<size_t>(pos - start + i)] = s * g;
        }
        pos += m;
    }
    ::close(fd);
    r.ok = true;
    return r;
}
} // namespace hvda::plugin
