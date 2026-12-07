#pragma once

#include <cstdint>
#include <filesystem>
#include <utility>
#include <vector>

// The timeline-indexed capture store of HVDA Editor for Logic (non-ARA, auto-capture). Framework-free
// (POSIX), so tests/plugin exercises it in every config.

namespace hvda::plugin
{
/// Sorted, disjoint, non-adjacent half-open sample intervals [start, end).
class IntervalSet
{
public:
    using Interval = std::pair<int64_t, int64_t>;

    void add(int64_t a, int64_t b);
    void subtract(int64_t a, int64_t b);
    void add(const IntervalSet& o);
    void subtract(const IntervalSet& o);
    void clear() { v_.clear(); }
    void clipTo(int64_t a, int64_t b);
    /// The parts of [a, b) inside the set.
    IntervalSet intersect(int64_t a, int64_t b) const;
    IntervalSet intersect(const IntervalSet& o) const;
    bool contains(int64_t a, int64_t b) const; ///< [a, b) entirely inside one interval (true when empty)
    bool overlaps(int64_t a, int64_t b) const;
    bool empty() const noexcept { return v_.empty(); }
    int64_t total() const noexcept;
    int64_t end() const noexcept { return v_.empty() ? 0 : v_.back().second; }
    const std::vector<Interval>& intervals() const noexcept { return v_; }
    bool operator==(const IntervalSet& o) const { return v_ == o.v_; }
    bool operator!=(const IntervalSet& o) const { return v_ != o.v_; }

private:
    std::vector<Interval> v_;
};

/// Captured audio on disk: one float32 WAV per session (`<dir>/capture.wav`, IEEE float, interleaved,
/// lossless), indexed by timeline sample (frame f of the data chunk = timeline sample f). Writes land at
/// their timeline offset with pwrite (gaps stay sparse holes that read as silence), and the RIFF / data
/// sizes are rewritten whenever the file grows, so the file is a valid WAV at every moment. Which frames
/// hold captured audio is NOT recorded here (silence is valid audio): the owner keeps that coverage.
///
/// The file is held with an exclusive flock while open, so two plug-in instances never write one
/// session (a duplicated track forks its session instead; see CaptureEngine).
///
/// Not synchronised: the owner serialises every call. Never used on the audio thread.
class CaptureStore
{
public:
    static constexpr const char* kFileName = "capture.wav";
    static constexpr int kMaxChannels = 8;

    enum class OpenResult
    {
        Ok,
        Missing, ///< open(): no file
        Locked,  ///< another instance holds it
        Invalid, ///< not a capture WAV with the expected format
        Failed   ///< I/O error
    };

    CaptureStore() = default;
    ~CaptureStore();
    CaptureStore(const CaptureStore&) = delete;
    CaptureStore& operator=(const CaptureStore&) = delete;

    /// Creates (or truncates) `<dir>/capture.wav` for `channels` channels at `sampleRate`.
    OpenResult create(const std::filesystem::path& dir, double sampleRate, int channels);
    /// Opens an existing capture; its format must match when expected values are > 0.
    OpenResult open(const std::filesystem::path& dir, double expectedRate = 0.0, int expectedChannels = 0);
    void close();
    /// Exchanges two stores (open files and locks included).
    void swap(CaptureStore& o) noexcept
    {
        std::swap(fd_, o.fd_);
        std::swap(rate_, o.rate_);
        std::swap(channels_, o.channels_);
        std::swap(frames_, o.frames_);
        path_.swap(o.path_);
        io_.swap(o.io_);
    }

    bool isOpen() const noexcept { return fd_ >= 0; }
    double sampleRate() const noexcept { return rate_; }
    int channels() const noexcept { return channels_; }
    /// Frames in the data chunk (captured or hole).
    int64_t frames() const noexcept { return frames_; }
    const std::filesystem::path& path() const noexcept { return path_; }

    /// Writes n frames at timeline position `pos` (>= 0) from planar `in[0..srcChannels)`; channels are
    /// mapped like the playback path (mono feeds every channel, extra channels are averaged / dropped).
    bool write(int64_t pos, const float* const* in, int srcChannels, int n);
    /// Reads n frames at `pos` into planar out[0..outChannels); frames outside the file are zero.
    bool read(int64_t pos, int64_t n, float* const* out, int outChannels);

private:
    bool writeHeader();
    OpenResult lockFile();

    int fd_ = -1;
    double rate_ = 0.0;
    int channels_ = 0;
    int64_t frames_ = 0;
    std::filesystem::path path_;
    std::vector<float> io_;
};

/// Real home directory (getpwuid, not $HOME: a sandboxed host gives the plug-in a container $HOME).
std::filesystem::path realHomeDirectory();
} // namespace hvda::plugin
