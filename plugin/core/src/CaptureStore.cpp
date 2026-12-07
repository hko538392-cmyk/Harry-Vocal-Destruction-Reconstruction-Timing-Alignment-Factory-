#include <hvda/plugin/CaptureStore.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>

#include <fcntl.h>
#include <pwd.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace hvda::plugin
{
// ---------------------------------------------------------------------------------------------
// IntervalSet

void IntervalSet::add(int64_t a, int64_t b)
{
    if (b <= a)
        return;
    // first interval whose end >= a (touching intervals merge)
    auto lo = std::lower_bound(v_.begin(), v_.end(), a, [](const Interval& x, int64_t p) { return x.second < p; });
    auto hi = lo;
    while (hi != v_.end() && hi->first <= b)
    {
        a = std::min(a, hi->first);
        b = std::max(b, hi->second);
        ++hi;
    }
    lo = v_.erase(lo, hi);
    v_.insert(lo, {a, b});
}

void IntervalSet::subtract(int64_t a, int64_t b)
{
    if (b <= a || v_.empty())
        return;
    std::vector<Interval> out;
    out.reserve(v_.size() + 1);
    for (const auto& x : v_)
    {
        if (x.second <= a || x.first >= b)
        {
            out.push_back(x);
            continue;
        }
        if (x.first < a)
            out.emplace_back(x.first, a);
        if (x.second > b)
            out.emplace_back(b, x.second);
    }
    v_.swap(out);
}

void IntervalSet::add(const IntervalSet& o)
{
    for (const auto& x : o.v_)
        add(x.first, x.second);
}

void IntervalSet::subtract(const IntervalSet& o)
{
    for (const auto& x : o.v_)
        subtract(x.first, x.second);
}

void IntervalSet::clipTo(int64_t a, int64_t b)
{
    *this = intersect(a, b);
}

IntervalSet IntervalSet::intersect(int64_t a, int64_t b) const
{
    IntervalSet r;
    if (b <= a)
        return r;
    for (const auto& x : v_)
    {
        const int64_t s = std::max(a, x.first), e = std::min(b, x.second);
        if (s < e)
            r.v_.emplace_back(s, e);
    }
    return r;
}

IntervalSet IntervalSet::intersect(const IntervalSet& o) const
{
    IntervalSet r;
    for (const auto& x : o.v_)
        for (const auto& y : intersect(x.first, x.second).v_)
            r.v_.push_back(y);
    return r;
}

bool IntervalSet::contains(int64_t a, int64_t b) const
{
    if (b <= a)
        return true;
    auto it = std::upper_bound(v_.begin(), v_.end(), a, [](int64_t p, const Interval& x) { return p < x.first; });
    if (it == v_.begin())
        return false;
    --it;
    return it->first <= a && it->second >= b;
}

bool IntervalSet::overlaps(int64_t a, int64_t b) const
{
    if (b <= a)
        return false;
    auto it = std::lower_bound(v_.begin(), v_.end(), a, [](const Interval& x, int64_t p) { return x.second <= p; });
    return it != v_.end() && it->first < b;
}

int64_t IntervalSet::total() const noexcept
{
    int64_t t = 0;
    for (const auto& x : v_)
        t += x.second - x.first;
    return t;
}

// ---------------------------------------------------------------------------------------------
// CaptureStore

namespace
{
constexpr int64_t kHeaderBytes = 44;

void put32(uint8_t* p, uint32_t v)
{
    for (int i = 0; i < 4; ++i)
        p[i] = static_cast<uint8_t>(v >> (8 * i));
}
void put16(uint8_t* p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}
uint32_t get32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16)
           | (static_cast<uint32_t>(p[3]) << 24);
}
uint16_t get16(const uint8_t* p)
{
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

bool pwriteAll(int fd, const void* data, size_t bytes, int64_t off)
{
    const auto* p = static_cast<const uint8_t*>(data);
    while (bytes > 0)
    {
        const ssize_t w = ::pwrite(fd, p, bytes, static_cast<off_t>(off));
        if (w < 0)
        {
            if (errno == EINTR)
                continue;
            return false;
        }
        p += w;
        off += w;
        bytes -= static_cast<size_t>(w);
    }
    return true;
}

/// Reads up to `bytes`; returns the count read (short at end of file), -1 on error.
int64_t preadSome(int fd, void* data, size_t bytes, int64_t off)
{
    auto* p = static_cast<uint8_t*>(data);
    int64_t done = 0;
    while (bytes > 0)
    {
        const ssize_t r = ::pread(fd, p, bytes, static_cast<off_t>(off));
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (r == 0)
            break;
        p += r;
        off += r;
        done += r;
        bytes -= static_cast<size_t>(r);
    }
    return done;
}
} // namespace

std::filesystem::path realHomeDirectory()
{
    if (const passwd* pw = ::getpwuid(::getuid()); pw != nullptr && pw->pw_dir != nullptr && *pw->pw_dir != '\0')
        return pw->pw_dir;
    if (const char* h = std::getenv("HOME"); h != nullptr && *h != '\0')
        return h;
    return "/tmp";
}

CaptureStore::~CaptureStore()
{
    close();
}

void CaptureStore::close()
{
    if (fd_ >= 0)
    {
        ::flock(fd_, LOCK_UN);
        ::close(fd_);
    }
    fd_ = -1;
    frames_ = 0;
}

CaptureStore::OpenResult CaptureStore::lockFile()
{
    if (::flock(fd_, LOCK_EX | LOCK_NB) != 0)
    {
        const bool busy = errno == EWOULDBLOCK;
        ::close(fd_);
        fd_ = -1;
        return busy ? OpenResult::Locked : OpenResult::Failed;
    }
    return OpenResult::Ok;
}

CaptureStore::OpenResult CaptureStore::create(const std::filesystem::path& dir, double sampleRate, int channels)
{
    close();
    if (sampleRate <= 0 || channels < 1 || channels > kMaxChannels)
        return OpenResult::Invalid;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    path_ = dir / kFileName;
    fd_ = ::open(path_.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd_ < 0)
        return OpenResult::Failed;
    if (const auto r = lockFile(); r != OpenResult::Ok)
        return r;
    if (::ftruncate(fd_, 0) != 0)
    {
        close();
        return OpenResult::Failed;
    }
    rate_ = sampleRate;
    channels_ = channels;
    frames_ = 0;
    if (!writeHeader())
    {
        close();
        return OpenResult::Failed;
    }
    return OpenResult::Ok;
}

CaptureStore::OpenResult CaptureStore::open(const std::filesystem::path& dir, double expectedRate, int expectedChannels)
{
    close();
    path_ = dir / kFileName;
    fd_ = ::open(path_.c_str(), O_RDWR | O_CLOEXEC);
    if (fd_ < 0)
        return errno == ENOENT ? OpenResult::Missing : OpenResult::Failed;
    if (const auto r = lockFile(); r != OpenResult::Ok)
        return r;
    uint8_t h[kHeaderBytes];
    if (preadSome(fd_, h, sizeof h, 0) != kHeaderBytes || std::memcmp(h, "RIFF", 4) != 0 || std::memcmp(h + 8, "WAVE", 4) != 0
        || std::memcmp(h + 12, "fmt ", 4) != 0 || get32(h + 16) != 16 || get16(h + 20) != 3 || get16(h + 34) != 32
        || std::memcmp(h + 36, "data", 4) != 0)
    {
        close();
        return OpenResult::Invalid;
    }
    const int ch = get16(h + 22);
    const double sr = static_cast<double>(get32(h + 24));
    if (ch < 1 || ch > kMaxChannels || sr <= 0 || (expectedRate > 0 && sr != expectedRate)
        || (expectedChannels > 0 && ch != expectedChannels))
    {
        close();
        return OpenResult::Invalid;
    }
    struct stat st{};
    if (::fstat(fd_, &st) != 0)
    {
        close();
        return OpenResult::Failed;
    }
    const int64_t block = static_cast<int64_t>(ch) * 4;
    const int64_t onDisk = std::max<int64_t>(0, static_cast<int64_t>(st.st_size) - kHeaderBytes);
    const int64_t declared = static_cast<int64_t>(get32(h + 40));
    rate_ = sr;
    channels_ = ch;
    frames_ = std::min(onDisk, declared) / block; // a truncated file loses its tail, never more
    return OpenResult::Ok;
}

bool CaptureStore::writeHeader()
{
    const int64_t dataBytes = frames_ * channels_ * 4;
    uint8_t h[kHeaderBytes];
    std::memcpy(h, "RIFF", 4);
    put32(h + 4, static_cast<uint32_t>(std::min<int64_t>(0xFFFFFFFFll, 36 + dataBytes)));
    std::memcpy(h + 8, "WAVE", 4);
    std::memcpy(h + 12, "fmt ", 4);
    put32(h + 16, 16);
    put16(h + 20, 3); // WAVE_FORMAT_IEEE_FLOAT
    put16(h + 22, static_cast<uint16_t>(channels_));
    put32(h + 24, static_cast<uint32_t>(rate_));
    put32(h + 28, static_cast<uint32_t>(rate_ * channels_ * 4));
    put16(h + 32, static_cast<uint16_t>(channels_ * 4));
    put16(h + 34, 32);
    std::memcpy(h + 36, "data", 4);
    put32(h + 40, static_cast<uint32_t>(std::min<int64_t>(0xFFFFFFFFll, dataBytes)));
    return pwriteAll(fd_, h, sizeof h, 0);
}

bool CaptureStore::write(int64_t pos, const float* const* in, int srcChannels, int n)
{
    if (fd_ < 0 || pos < 0 || n <= 0 || srcChannels <= 0 || in == nullptr)
        return n <= 0;
    const int ch = channels_;
    io_.resize(static_cast<size_t>(n) * static_cast<size_t>(ch));
    for (int i = 0; i < n; ++i)
        for (int c = 0; c < ch; ++c)
        {
            float v;
            if (srcChannels == ch)
                v = in[c][i];
            else if (srcChannels == 1)
                v = in[0][i];
            else if (ch == 1)
            {
                float s = 0.0f;
                for (int k = 0; k < srcChannels; ++k)
                    s += in[k][i];
                v = s / static_cast<float>(srcChannels);
            }
            else
                v = c < srcChannels ? in[c][i] : 0.0f;
            io_[static_cast<size_t>(i) * static_cast<size_t>(ch) + static_cast<size_t>(c)] = v;
        }
    const int64_t off = kHeaderBytes + pos * ch * 4;
    if (!pwriteAll(fd_, io_.data(), io_.size() * sizeof(float), off))
        return false;
    if (pos + n > frames_)
    {
        frames_ = pos + n;
        return writeHeader();
    }
    return true;
}

bool CaptureStore::read(int64_t pos, int64_t n, float* const* out, int outChannels)
{
    if (n <= 0)
        return true;
    for (int c = 0; c < outChannels; ++c)
        std::memset(out[c], 0, static_cast<size_t>(n) * sizeof(float));
    if (fd_ < 0)
        return false;
    const int64_t a = std::max<int64_t>(pos, 0), b = std::min<int64_t>(pos + n, frames_);
    if (a >= b)
        return true;
    const int ch = channels_;
    const int64_t m = b - a;
    io_.resize(static_cast<size_t>(m) * static_cast<size_t>(ch));
    const int64_t got = preadSome(fd_, io_.data(), io_.size() * sizeof(float), kHeaderBytes + a * ch * 4);
    if (got < 0)
        return false;
    const int64_t frames = got / (ch * 4);
    for (int c = 0; c < outChannels; ++c)
    {
        float* d = out[c] + (a - pos);
        for (int64_t i = 0; i < frames; ++i)
        {
            float v;
            if (outChannels == ch)
                v = io_[static_cast<size_t>(i * ch + c)];
            else if (ch == 1)
                v = io_[static_cast<size_t>(i)];
            else if (outChannels == 1)
            {
                float s = 0.0f;
                for (int k = 0; k < ch; ++k)
                    s += io_[static_cast<size_t>(i * ch + k)];
                v = s / static_cast<float>(ch);
            }
            else
                v = c < ch ? io_[static_cast<size_t>(i * ch + c)] : 0.0f;
            d[i] = v;
        }
    }
    return true;
}
} // namespace hvda::plugin
