#include <hvda/plugin/CaptureEngine.h>

#include <hvda/persist/SessionMirror.h>
#include <hvda/render/RenderCache.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>

#include <sys/clonefile.h>

namespace hvda::plugin
{
// ---------------------------------------------------------------------------------------------
// FIFO: single producer (audio thread), single consumer (capture worker). Preallocated and sized in
// FRAMES (not blocks): hosts prepare with a large maximum block but often process in 32-128-frame slices,
// so a ring of maxBlock-sized slots would hold a fraction of the intended time. Audio goes into a planar
// frame ring; each block is a small header pointing into it. push / pop are a few atomic loads / stores
// and memcpy; a block never wraps (the tail of the ring is skipped instead).

class CaptureFifo
{
public:
    struct Header
    {
        int64_t pos = 0;
        int n = 0;
        int ch = 0;
        double rate = 0.0;
        bool gap = false;  ///< blocks before this one were lost (FIFO full): never contiguous
        bool stop = false; ///< transport stopped (n == 0)
        size_t offset = 0;      ///< frame offset of the block in the ring
        uint64_t dataEnd = 0;   ///< producer frame counter after this block (released on pop)
    };

    /// `frames` of audio per channel; `headers` blocks in flight at most.
    CaptureFifo(size_t frames, size_t headers, int maxBlock, int channels)
        : frames_(std::max<size_t>(frames, static_cast<size_t>(std::max(1, maxBlock)) * 2)), headers_(std::max<size_t>(headers, 4)),
          channels_(std::clamp(channels, 1, CaptureEngine::kMaxChannels)), hdr_(headers_),
          data_(frames_ * static_cast<size_t>(channels_), 0.0f)
    {
    }

    int channels() const noexcept { return channels_; }
    size_t frames() const noexcept { return frames_; }

    bool push(const Header& h, const float* const* in) noexcept
    {
        const uint64_t wh = wh_.load(std::memory_order_relaxed);
        if (wh - rh_.load(std::memory_order_acquire) >= headers_)
            return false;
        const size_t n = static_cast<size_t>(std::max(0, h.n));
        if (n > frames_ / 2)
            return false;
        uint64_t w = wd_;
        size_t off = static_cast<size_t>(w % frames_);
        if (off + n > frames_)
        {
            w += frames_ - off; // skip the tail: blocks stay contiguous for the consumer
            off = 0;
        }
        if (w + n - rd_.load(std::memory_order_acquire) > frames_)
            return false;
        Header& d = hdr_[static_cast<size_t>(wh % headers_)];
        d = h;
        d.ch = std::min(h.ch, channels_);
        d.n = static_cast<int>(n);
        d.offset = off;
        d.dataEnd = w + n;
        for (int c = 0; c < d.ch && n > 0; ++c)
            std::memcpy(plane(c) + off, in[c], n * sizeof(float));
        wd_ = w + n;
        wh_.store(wh + 1, std::memory_order_release);
        return true;
    }

    /// Consumer: the oldest block (valid until pop()), or null.
    const Header* front(std::array<const float*, CaptureEngine::kMaxChannels>& planes) noexcept
    {
        const uint64_t rh = rh_.load(std::memory_order_relaxed);
        if (rh == wh_.load(std::memory_order_acquire))
            return nullptr;
        const Header& h = hdr_[static_cast<size_t>(rh % headers_)];
        for (int c = 0; c < channels_; ++c)
            planes[static_cast<size_t>(c)] = plane(c) + h.offset;
        return &h;
    }
    void pop() noexcept
    {
        const uint64_t rh = rh_.load(std::memory_order_relaxed);
        rd_.store(hdr_[static_cast<size_t>(rh % headers_)].dataEnd, std::memory_order_release);
        rh_.store(rh + 1, std::memory_order_release);
    }
    bool empty() const noexcept { return rh_.load() == wh_.load(); }

private:
    float* plane(int c) noexcept { return data_.data() + static_cast<size_t>(c) * frames_; }

    const size_t frames_, headers_;
    const int channels_;
    std::vector<Header> hdr_;
    std::vector<float> data_;
    uint64_t wd_ = 0;                  ///< producer only
    std::atomic<uint64_t> rd_{0};      ///< frames released by the consumer
    std::atomic<uint64_t> wh_{0}, rh_{0};
};

// ---------------------------------------------------------------------------------------------
// manifest

namespace
{
void put64(std::vector<uint8_t>& v, uint64_t x)
{
    for (int i = 0; i < 8; ++i)
        v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}
uint64_t get64(const uint8_t* p)
{
    uint64_t x = 0;
    for (int i = 0; i < 8; ++i)
        x |= static_cast<uint64_t>(p[i]) << (8 * i);
    return x;
}
constexpr uint32_t kManifestVersion = 2;

std::array<uint8_t, 16> randomKey()
{
    std::random_device rd;
    std::array<uint8_t, 16> k{};
    for (;;)
    {
        for (size_t i = 0; i < k.size(); i += 4)
        {
            const uint32_t r = rd();
            for (size_t j = 0; j < 4; ++j)
                k[i + j] = static_cast<uint8_t>(r >> (8 * j));
        }
        if (std::any_of(k.begin(), k.end(), [](uint8_t b) { return b != 0; }))
            return k;
    }
}

SourceDesc descOf(double rate, int ch, int64_t len)
{
    SourceDesc d;
    d.persistentId = CaptureEngine::kSourceId;
    d.sampleRate = rate > 0 ? rate : 48000.0;
    d.channels = std::max(1, ch);
    d.length = std::max<int64_t>(0, len);
    return d;
}
} // namespace

std::vector<uint8_t> CaptureManifest::encode() const
{
    std::vector<uint8_t> v = {'H', 'V', 'L', 'G'};
    put64(v, kManifestVersion);
    uint64_t rb = 0;
    std::memcpy(&rb, &sampleRate, sizeof rb);
    put64(v, rb);
    put64(v, static_cast<uint64_t>(channels));
    put64(v, coverage.intervals().size());
    for (const auto& [a, b] : coverage.intervals())
    {
        put64(v, static_cast<uint64_t>(a));
        put64(v, static_cast<uint64_t>(b));
    }
    // v2
    put64(v, static_cast<uint64_t>(origin));
    put64(v, static_cast<uint64_t>(chunkFrames));
    put64(v, fingerprints.size());
    for (const auto& [k, h] : fingerprints)
    {
        put64(v, static_cast<uint64_t>(k));
        put64(v, h);
    }
    return v;
}

bool CaptureManifest::decode(const std::vector<uint8_t>& bytes, CaptureManifest& out)
{
    if (bytes.size() < 36 || std::memcmp(bytes.data(), "HVLG", 4) != 0)
        return false;
    const uint8_t* p = bytes.data() + 4;
    const uint64_t version = get64(p);
    if (version != 1 && version != kManifestVersion)
        return false;
    CaptureManifest m;
    const uint64_t rb = get64(p + 8);
    std::memcpy(&m.sampleRate, &rb, sizeof rb);
    m.channels = static_cast<int>(get64(p + 16));
    const uint64_t count = get64(p + 24);
    if (count > (bytes.size() - 36) / 16)
        return false;
    size_t at = 36 + count * 16;
    if (version == 1 ? bytes.size() != at : bytes.size() < at + 24)
        return false;
    if (!(m.sampleRate > 0 && m.sampleRate < 1.0e7) || m.channels < 1 || m.channels > CaptureStore::kMaxChannels)
        return false;
    for (uint64_t i = 0; i < count; ++i)
    {
        const auto a = static_cast<int64_t>(get64(p + 32 + i * 16)), b = static_cast<int64_t>(get64(p + 40 + i * 16));
        if (a < 0 || b <= a)
            return false;
        m.coverage.add(a, b);
    }
    if (version >= 2)
    {
        m.origin = static_cast<int64_t>(get64(bytes.data() + at));
        m.chunkFrames = static_cast<int64_t>(get64(bytes.data() + at + 8));
        const uint64_t fpCount = get64(bytes.data() + at + 16);
        at += 24;
        if (m.origin < 0 || m.chunkFrames < 0 || fpCount > (bytes.size() - at) / 16 || bytes.size() != at + fpCount * 16)
            return false;
        if (fpCount > 0 && m.chunkFrames <= 0)
            return false;
        int64_t prev = -1;
        for (uint64_t i = 0; i < fpCount; ++i)
        {
            const auto k = static_cast<int64_t>(get64(bytes.data() + at + i * 16));
            if (k <= prev)
                return false;
            prev = k;
            m.fingerprints.emplace_back(k, get64(bytes.data() + at + i * 16 + 8));
        }
    }
    out = std::move(m);
    return true;
}

namespace
{
/// Content fingerprint of the store's frames inside `span` (64-bit FNV-1a over the float bit patterns of
/// every channel, plus the span bounds). Changes whenever any captured sample in the span changes.
uint64_t fingerprintOf(CaptureStore& st, const IntervalSet& span, std::vector<std::vector<float>>& scratch)
{
    constexpr uint64_t kPrime = 0x100000001b3ull;
    uint64_t h = 0xcbf29ce484222325ull;
    const auto mix = [&](uint64_t x) {
        h ^= x;
        h *= kPrime;
    };
    const int ch = std::max(1, st.channels());
    constexpr int64_t kPiece = 16384;
    scratch.resize(static_cast<size_t>(ch));
    std::array<float*, CaptureStore::kMaxChannels> p{};
    for (int c = 0; c < ch; ++c)
    {
        scratch[static_cast<size_t>(c)].resize(static_cast<size_t>(kPiece));
        p[static_cast<size_t>(c)] = scratch[static_cast<size_t>(c)].data();
    }
    for (const auto& [a, b] : span.intervals())
    {
        mix(static_cast<uint64_t>(a));
        mix(static_cast<uint64_t>(b));
        for (int64_t x = a; x < b; x += kPiece)
        {
            const int64_t m = std::min(kPiece, b - x);
            if (!st.read(x, m, p.data(), ch))
                return 0; // unreadable: never matches a real fingerprint
            for (int c = 0; c < ch; ++c)
                for (int64_t i = 0; i < m; ++i)
                {
                    uint32_t bits = 0;
                    std::memcpy(&bits, &p[static_cast<size_t>(c)][i], sizeof bits);
                    mix(bits);
                }
        }
    }
    return h == 0 ? 1 : h; // 0 is reserved for "never matches"
}

/// The live input of a block mapped to `sch` capture channels (as CaptureStore::write maps it).
inline float mappedLive(const float* const* in, int ch, int sch, int c, int64_t i) noexcept
{
    if (ch == sch)
        return in[c][i];
    if (ch == 1)
        return in[0][i];
    if (sch == 1)
    {
        float s = 0.0f;
        for (int k = 0; k < ch; ++k)
            s += in[k][i];
        return s / static_cast<float>(ch);
    }
    return c < ch ? in[c][i] : 0.0f;
}

/// The change-detection rule: RMS(live - capture) > max(abs, rel * RMS(capture)).
inline bool differs(double diff2, double ref2, double count, float tolAbs, float tolRel) noexcept
{
    if (count <= 0)
        return false;
    const double rmsDiff = std::sqrt(diff2 / count), rmsRef = std::sqrt(ref2 / count);
    return rmsDiff > std::max(static_cast<double>(tolAbs), static_cast<double>(tolRel) * rmsRef);
}

constexpr int64_t kCompareFrames = 1024; ///< change-detection unit (independent of the host block size)
} // namespace

// ---------------------------------------------------------------------------------------------
// the core's view of the capture

class CaptureEngine::Reader : public SourceReader
{
public:
    explicit Reader(CaptureEngine& e) : e_(e) {}
    bool read(int64_t start, int64_t n, float* const* out, int channels) override { return e_.readForCore(start, n, out, channels); }

private:
    CaptureEngine& e_;
};

std::filesystem::path CaptureEngine::defaultCapturesRoot()
{
    return realHomeDirectory() / "Music" / "HVDA" / "Captures";
}

CaptureEngine::CaptureEngine(Config cfg) : cfg_(std::move(cfg))
{
    if (cfg_.capturesRoot.empty())
        cfg_.capturesRoot = defaultCapturesRoot();
    ControllerCore::Config cc;
    cc.mirrorRoot = cfg_.mirrorRoot;
    cc.mirrorDebounce = std::chrono::milliseconds(250);
    cc.renderWorkers = std::max(1, cfg_.renderWorkers);
    cc.analysisWorkers = std::max(1, cfg_.analysisWorkers);
    cc.renderOverride = cfg_.renderOverride;
    cc.sourceHashes = false;
    cc.onSourceStatus = [this](const std::string&) { coreChanged_.store(true); };
    core_ = std::make_unique<ControllerCore>(std::move(cc));
    key_ = randomKey();
    dir_ = cfg_.capturesRoot / sessionKeyHex(key_);
    core_->setSessionKey(key_);
    core_->sourceCreated(descOf(0.0, 1, 0));
    handle_ = core_->modificationCreated(kModId, kSourceId, std::nullopt);
    reader_ = std::make_shared<Reader>(*this);
    worker_ = std::thread([this] { workerLoop(); });
}

CaptureEngine::~CaptureEngine()
{
    stopping_.store(true);
    pauseReq_.store(false);
    if (worker_.joinable())
        worker_.join();
    core_->sampleAccessChanged(kSourceId, false, nullptr); // returns once no read is in flight
    core_.reset();                                         // joins analysis / render workers, flushes the mirror
    std::lock_guard<CheckedMutex> lk(mu_);
    store_.close();
}

// ---------------------------------------------------------------------------------------------
// host

void CaptureEngine::prepare(double sampleRate, int maxBlock, int channels)
{
    maxBlock_ = std::max(1, maxBlock);
    channels_ = std::clamp(channels, 1, kMaxChannels);
    hostRate_.store(sampleRate);
    // fifoSeconds of audio at this rate whatever the block size; headers for blocks down to 16 frames.
    const auto frames = static_cast<size_t>(std::ceil(cfg_.fifoSeconds * std::max(1.0, sampleRate))) + static_cast<size_t>(maxBlock_) * 2;
    auto fifo = std::make_unique<CaptureFifo>(frames, frames / 16 + 64, maxBlock_, channels_);
    scratch_.assign(kMaxChannels, std::vector<float>(static_cast<size_t>(maxBlock_), 0.0f));
    for (int c = 0; c < kMaxChannels; ++c)
        scratchPtrs_[static_cast<size_t>(c)] = scratch_[static_cast<size_t>(c)].data();
    mask_.assign(static_cast<size_t>(maxBlock_), 0);
    fadeGain_ = 0.0;
    fadeNext_ = std::numeric_limits<int64_t>::min();
    {
        std::lock_guard<std::mutex> fl(fifoMu_); // the worker drains the old FIFO under this lock
        fifo_ = std::move(fifo);
    }
    wasPlaying_ = false;
    gapPending_ = true;
}

void CaptureEngine::process(float* const* io, int channels, int n, const CaptureTransport& t, bool realtime) noexcept
{
    RtScope rt(mu_);
    CaptureFifo* fifo = fifo_.get();
    if (fifo == nullptr || io == nullptr || n <= 0 || channels <= 0)
        return;
    const int ch = std::min(channels, kMaxChannels);
    const double rate = hostRate_.load();
    const double storeRate = storeRate_.load();
    const bool rateOk = storeRate == 0.0 || storeRate == rate;
    const bool playing = t.playing && t.hasPosition && rateOk;

    if (!playing)
    {
        if (wasPlaying_)
        {
            CaptureFifo::Header h;
            h.stop = true;
            h.rate = rate;
            fifo->push(h, io); // best effort: the worker also notices the idle transport
        }
        wasPlaying_ = false;
        gapPending_ = true;
        fadeNext_ = std::numeric_limits<int64_t>::min(); // the next output starts fresh (no fade into it)
        dcNext_ = std::numeric_limits<int64_t>::min();
        dcLeft_ = 0;
        return; // pass-through
    }
    wasPlaying_ = true;

    for (int off = 0; off < n; off += maxBlock_)
    {
        const int m = std::min(maxBlock_, n - off);
        std::array<float*, kMaxChannels> sub{};
        for (int c = 0; c < ch; ++c)
            sub[static_cast<size_t>(c)] = io[c] + off;
        const int64_t pos = t.timeInSamples + off;

        // 1. capture (before the output overwrites the input)
        CaptureFifo::Header h;
        h.pos = pos;
        h.n = m;
        h.ch = ch;
        h.rate = rate;
        h.gap = gapPending_;
        bool pushed = fifo->push(h, sub.data());
        if (!pushed && !realtime)
        {
            // Offline: the bounce may wait for the worker (never the realtime thread).
            const auto deadline = std::chrono::steady_clock::now() + cfg_.offlineTimeout;
            while (!pushed && std::chrono::steady_clock::now() < deadline)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                pushed = fifo->push(h, sub.data());
            }
        }
        if (pushed)
            gapPending_ = false;
        else
        {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            gapPending_ = true;
        }

        // 2. output: processed audio where captured + analysed, the live input elsewhere
        const int64_t capPos = pos - origin_.load(std::memory_order_acquire);
        renderOutput(sub.data(), ch, m, capPos, realtime);
        overlayAligned(sub.data(), ch, m, capPos, realtime);
        declick(sub.data(), ch, m, capPos);
    }
}

void CaptureEngine::offlineWaitFor(int64_t a, int64_t b) noexcept
{
    const auto deadline = std::chrono::steady_clock::now() + cfg_.offlineTimeout;
    const auto overlaps = [&](const std::vector<IntervalSet::Interval>& v) {
        for (const auto& [s, e] : v)
            if (s < b && e > a)
                return true;
        return false;
    };
    // 1. captured spans already handed to the core (e.g. a restored session): wait until analysed
    for (;;)
    {
        bool pending = false;
        {
            auto g = map_.acquire();
            pending = g && overlaps(g->pending);
        }
        if (!pending)
            break;
        if (core_->sourceStatus(kSourceId).state == AnalysisState::Failed)
            break;
        if (std::chrono::steady_clock::now() >= deadline)
        {
            core_->noteOfflineRenderFailure();
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    // 2. edits: wait for the renders overlapping the block
    bool any = false;
    {
        auto g = map_.acquire();
        any = g && overlaps(g->valid);
    }
    if (!any)
        return;
    const auto now = std::chrono::steady_clock::now();
    const auto left = deadline > now ? std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now) : std::chrono::milliseconds(0);
    if (!core_->waitForRender(*handle_, a, b, left))
        core_->noteOfflineRenderFailure();
}

void CaptureEngine::renderOutput(float* const* io, int ch, int n, int64_t pos, bool realtime) noexcept
{
    // `pos` is in capture samples (timeline - origin)
    renderPlayed_ = false;
    const bool contiguous = pos == fadeNext_;
    const bool fullAtEntry = contiguous && fadeGain_ >= 1.0; // the render played up to this block
    fadeNext_ = pos + n;
    if (realtime && core_->auditionOriginal())
    {
        fadeGain_ = 0.0;
        return; // A/B: the original is the live input
    }
    if (!realtime)
        offlineWaitFor(pos, pos + n);
    auto mg = map_.acquire();
    if (!mg || !mg->audio || mg->valid.empty())
    {
        fadeGain_ = 0.0;
        return;
    }
    auto rg = handle_->acquire();
    if (!rg || !rg->cache || !rg->analysis || rg->audio.get() != mg->audio.get())
    {
        fadeGain_ = 0.0;
        return; // the core's current samples are not the ones the map describes
    }
    if (realtime && !handle_->audible())
    {
        for (int c = 0; c < ch; ++c)
            std::memset(io[c], 0, static_cast<size_t>(n) * sizeof(float));
        fadeGain_ = 0.0;
        return;
    }
    if (n > static_cast<int>(mask_.size()))
        return; // never: process() splits into maxBlock_ sub-blocks
    const AudioBuffer& src = *mg->audio;
    const int sch = std::clamp(static_cast<int>(src.data.size()), 1, kMaxChannels);
    const auto& v = mg->valid;
    const auto first = std::lower_bound(v.begin(), v.end(), pos, [](const IntervalSet::Interval& x, int64_t p) { return x.second <= p; });

    // 1. Which samples play the render: valid AND the live input is still the analysed audio. The live
    //    input must still be the audio the render was made from: compare it with the analysed capture
    //    (the change-detection tolerance; O(n), no allocation). Where the track changed, the live input
    //    plays (never the stale render, offline included) and the worker is told.
    std::fill(mask_.begin(), mask_.begin() + n, uint8_t{0});
    bool overridden = false, anyValid = false;
    for (auto it = first; it != v.end() && it->first < pos + n; ++it)
    {
        const int64_t a = std::max(pos, it->first), b = std::min(pos + n, it->second);
        if (a >= b || static_cast<int64_t>(src.frames()) < b || static_cast<int>(src.data.size()) < sch)
            continue;
        anyValid = true;
        const int m = static_cast<int>(b - a), off = static_cast<int>(a - pos);
        double diff2 = 0.0, ref2 = 0.0;
        for (int c = 0; c < sch; ++c)
        {
            const float* st = src.data[static_cast<size_t>(c)].data() + a;
            for (int i = 0; i < m; ++i)
            {
                const float lv = mappedLive(io, ch, sch, c, off + i);
                const double d = static_cast<double>(lv) - st[i];
                diff2 += d * d;
                ref2 += static_cast<double>(st[i]) * st[i];
            }
        }
        if (differs(diff2, ref2, static_cast<double>(m) * sch, cfg_.toleranceAbs, cfg_.toleranceRel))
            overridden = true;
        else
            std::fill(mask_.begin() + off, mask_.begin() + off + m, uint8_t{1});
    }
    if (overridden)
        liveOverrides_.fetch_add(1, std::memory_order_relaxed);
    if (!anyValid && fadeGain_ == 0.0)
        return; // nothing to play or fade: the live input

    // 2. The render of the whole block (zero where the cache has none).
    const int cch = std::clamp(rg->cache->channels(), 1, kMaxChannels);
    rg->cache->read(pos, scratchPtrs_.data(), cch, n);
    const auto renderOut = [&](int oc, int i) noexcept -> float {
        // the render mapped to the output channels (as before: average for a mono output, silence for
        // output channels the render does not have)
        if (cch == ch)
            return scratchPtrs_[static_cast<size_t>(oc)][i];
        if (cch == 1)
            return scratchPtrs_[0][i];
        if (ch == 1)
        {
            float s = 0.0f;
            for (int c = 0; c < cch; ++c)
                s += scratchPtrs_[static_cast<size_t>(c)][i];
            return s / static_cast<float>(cch);
        }
        return oc < cch ? scratchPtrs_[static_cast<size_t>(oc)][i] : 0.0f;
    };

    // 3. Fade law for this block: blend of equal-power (uncorrelated) and linear (correlated).
    double ll = 0.0, rr = 0.0, lr = 0.0;
    for (int oc = 0; oc < ch; ++oc)
        for (int i = 0; i < n; ++i)
        {
            const double l = io[oc][i], r = renderOut(oc, i);
            ll += l * l;
            rr += r * r;
            lr += l * r;
        }
    const double rho = (ll > 1.0e-12 && rr > 1.0e-12) ? std::clamp(lr / std::sqrt(ll * rr), 0.0, 1.0) : 0.0;
    const double rate = hostRate_.load();
    const double fadeFrames = std::max(1.0, cfg_.crossfadeSeconds * (rate > 0 ? rate : 48000.0));
    const double step = 1.0 / fadeFrames;
    constexpr double kHalfPi = 1.5707963267948966;

    // 4. Mix. The render weight g moves toward the target by `step` per sample; before a playable span
    //    ends it is capped so it reaches 0 exactly at the end (the render does not exist past it); where
    //    no render exists it is 0. A non-contiguous block starts at its target (a locate: no fade).
    auto it = first;
    for (int i = 0; i < n; ++i)
    {
        const int64_t p = pos + i;
        while (it != v.end() && it->second <= p)
            ++it;
        const bool avail = it != v.end() && it->first <= p;
        const double cap = avail ? std::min(1.0, static_cast<double>(it->second - p) / fadeFrames) : 0.0;
        const double target = std::min(mask_[static_cast<size_t>(i)] ? 1.0 : 0.0, cap);
        double g = fadeGain_;
        if (i == 0 && !contiguous)
            g = target;
        else if (g < target)
            g = std::min(target, g + step);
        else if (g > target)
            g = std::max(target, g - step);
        g = std::min(g, cap);
        fadeGain_ = g;
        if (g <= 0.0)
            continue; // the live input
        if (g >= 1.0 && fullAtEntry && !overridden && i == n - 1)
            renderPlayed_ = true;
        if (g >= 1.0)
        {
            for (int oc = 0; oc < ch; ++oc)
                io[oc][i] = renderOut(oc, i);
            continue;
        }
        const double wr = rho * g + (1.0 - rho) * std::sin(g * kHalfPi);
        const double wl = rho * (1.0 - g) + (1.0 - rho) * std::cos(g * kHalfPi);
        for (int oc = 0; oc < ch; ++oc)
        {
            const float l = io[oc][i], r = renderOut(oc, i);
            if (l != r) // a bit-identical sample passes as is
                io[oc][i] = static_cast<float>(wl * l + wr * r);
        }
    }
}

// ---------------------------------------------------------------------------------------------
// vocal sync

AlignSource CaptureEngine::alignSource() const
{
    AlignSource a;
    a.editGeneration = core_->editGeneration();
    a.renderPending = core_->renderPending(kModId);
    a.hasEdits = !core_->editSnapshot(kModId).noteEdits.empty();
    a.origin = origin_.load();
    a.sampleRate = storeRate_.load();
    auto rg = handle_->acquire();
    std::lock_guard<CheckedMutex> lk(mu_);
    if (rg && rg->analysis && rg->audio && rg->audio.get() == mapAudio_.get())
    {
        a.analysis = rg->analysis;
        a.spans = valid_.intervals();
    }
    return a;
}

bool CaptureEngine::readEditedRender(int64_t start, int64_t n, int channels, std::vector<std::vector<float>>& out) const
{
    auto rg = handle_->acquire();
    if (!rg || !rg->cache || n <= 0 || channels <= 0 || channels > kMaxChannels)
        return false;
    out.assign(static_cast<size_t>(channels), std::vector<float>(static_cast<size_t>(n), 0.0f));
    std::array<float*, kMaxChannels> p{};
    constexpr int64_t kChunk = 1 << 14;
    for (int64_t off = 0; off < n; off += kChunk)
    {
        const int m = static_cast<int>(std::min(kChunk, n - off));
        for (int c = 0; c < channels; ++c)
            p[static_cast<size_t>(c)] = out[static_cast<size_t>(c)].data() + off;
        rg->cache->read(start + off, p.data(), channels, m);
    }
    return true;
}

void CaptureEngine::publishAlignedLayer(std::shared_ptr<const AlignedLayer> layer)
{
    auto h = std::make_unique<LayerHolder>();
    h->layer = std::move(layer);
    layer_.publish(std::move(h));
    layer_.reclaim();
    generation_.fetch_add(1);
}

std::shared_ptr<const AlignedLayer> CaptureEngine::alignedLayer() const
{
    auto g = layer_.acquire();
    return g ? g->layer : nullptr;
}

void CaptureEngine::overlayAligned(float* const* io, int ch, int n, int64_t pos, bool realtime) noexcept
{
    // Audio thread: one RtSlot acquire, pointer / integer compares and a sample loop. No allocation, lock
    // or I/O. Valid only while the render played throughout this block (not muted / overridden / A-B) and
    // the layer still belongs to the core's current samples and edits.
    ovFirstW_ = ovLastW_ = 0.0;
    if (!renderPlayed_ || ch <= 0 || n <= 0)
        return;
    if (realtime && (core_->auditionOriginal() || !handle_->audible()))
        return;
    auto lg = layer_.acquire();
    if (!lg || !lg->layer || lg->layer->pieces.empty())
        return;
    const AlignedLayer& L = *lg->layer;
    if (L.editGeneration != core_->editGeneration())
        return;
    auto rg = handle_->acquire();
    if (!rg || !rg->analysis || rg->audio.get() != L.sourceKey.get())
        return;
    const double rate = hostRate_.load();
    const double fade = std::max(1.0, cfg_.crossfadeSeconds * (rate > 0 ? rate : 48000.0));
    constexpr double kHalfPi = 1.5707963267948966;
    const auto& pcs = L.pieces;
    auto it = std::lower_bound(pcs.begin(), pcs.end(), pos, [](const AlignedLayer::Piece& x, int64_t p) { return x.end <= p; });
    for (; it != pcs.end() && it->start < pos + n; ++it)
    {
        const int pch = static_cast<int>(it->data.size());
        if (pch == 0)
            continue;
        const int64_t a = std::max(pos, it->start), b = std::min(pos + n, it->end);
        for (int64_t p = a; p < b; ++p)
        {
            const double w = std::min(1.0, static_cast<double>(std::min(p - it->start + 1, it->end - p)) / fade);
            const double wr = std::sin(w * kHalfPi), wl = std::cos(w * kHalfPi);
            const int i = static_cast<int>(p - pos);
            if (i == 0)
                ovFirstW_ = wr;
            if (i == n - 1)
                ovLastW_ = wr;
            const size_t k = static_cast<size_t>(p - it->start);
            for (int oc = 0; oc < ch; ++oc)
            {
                float r;
                if (pch == ch)
                    r = it->data[static_cast<size_t>(oc)][k];
                else if (pch == 1)
                    r = it->data[0][k];
                else if (ch == 1)
                {
                    float s = 0.0f;
                    for (int c = 0; c < pch; ++c)
                        s += it->data[static_cast<size_t>(c)][k];
                    r = s / static_cast<float>(pch);
                }
                else
                    r = oc < pch ? it->data[static_cast<size_t>(oc)][k] : 0.0f;
                io[oc][i] = static_cast<float>(wl * io[oc][i] + wr * r);
            }
        }
    }
}

void CaptureEngine::declick(float* const* io, int ch, int n, int64_t pos) noexcept
{
    // Audio thread: arithmetic on a few floats. Where the overlay's weight jumps between two contiguous
    // blocks (a layer published, withdrawn or invalidated; the render starting to play) the output would
    // step by the alignment shift. Offset the block by the step and let the offset decay linearly.
    const double rate = hostRate_.load();
    const int len = std::max(1, static_cast<int>(cfg_.crossfadeSeconds * (rate > 0 ? rate : 48000.0)));
    const bool contiguous = dcNext_ == pos;
    if (!contiguous)
        dcLeft_ = 0;
    if (dcLeft_ > 0)
    {
        const int k = std::min(n, dcLeft_);
        for (int c = 0; c < ch; ++c)
            for (int i = 0; i < k; ++i)
                io[c][i] += dcOff_[static_cast<size_t>(c)] * static_cast<float>(dcLeft_ - i) / static_cast<float>(dcLen_);
        dcLeft_ -= k;
    }
    if (contiguous && std::fabs(ovFirstW_ - dcLastW_) > 0.2)
    {
        for (int c = 0; c < ch; ++c)
            dcOff_[static_cast<size_t>(c)] = dcLast_[static_cast<size_t>(c)] - io[c][0];
        dcLen_ = len;
        dcLeft_ = len;
        const int k = std::min(n, dcLeft_);
        for (int c = 0; c < ch; ++c)
            for (int i = 0; i < k; ++i)
                io[c][i] += dcOff_[static_cast<size_t>(c)] * static_cast<float>(dcLeft_ - i) / static_cast<float>(dcLen_);
        dcLeft_ -= k;
    }
    for (int c = 0; c < ch; ++c)
        dcLast_[static_cast<size_t>(c)] = io[c][n - 1];
    dcLastW_ = ovLastW_;
    dcNext_ = pos + n;
}

// ---------------------------------------------------------------------------------------------
// capture worker

void CaptureEngine::workerLoop()
{
    int idleLoops = 0;
    while (!stopping_.load())
    {
        if (pauseReq_.load())
        {
            std::lock_guard<CheckedMutex> lk(mu_);
            pauseAck_.store(true);
            while (pauseReq_.load() && !stopping_.load())
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            pauseAck_.store(false);
            continue;
        }
        // a restore's capture load comes before any audio of the restored session
        try
        {
            runLoad();
        }
        catch (...)
        {
        }
        const uint64_t ov = liveOverrides_.load(std::memory_order_relaxed);
        if (ov != seenOverrides_)
        {
            // The audio thread played the live input where it differed from the analysed capture. Those
            // blocks are in the FIFO too: the change rule (grace + persistence) decides on a re-capture.
            seenOverrides_ = ov;
            generation_.fetch_add(1);
        }
        bool any = false;
        {
            std::lock_guard<std::mutex> fl(fifoMu_);
            if (fifo_)
            {
                std::array<const float*, kMaxChannels> planes{};
                for (int k = 0; k < 256; ++k)
                {
                    const CaptureFifo::Header* h = fifo_->front(planes);
                    if (h == nullptr)
                        break;
                    if (loading_.load())
                    {
                        // A restore is pending / running (setState sets loading_ under fifoMu_, so this
                        // check cannot race it): its file must not be written. Drop the block and break
                        // the run; the next pass re-captures anything missing.
                        run_ = Run{};
                        fifo_->pop();
                        any = true;
                        continue;
                    }
                    try
                    {
                        handleSlot(h->pos, h->n, h->ch, h->rate, h->gap, h->stop, planes.data());
                    }
                    catch (...)
                    {
                    }
                    fifo_->pop();
                    any = true;
                }
            }
        }
        try
        {
            if (coreChanged_.exchange(false))
                syncMapFromCore();
            maybeRefresh();
        }
        catch (...)
        {
        }
        // Poll (the audio thread never signals): every 2 ms while audio flows, backing off to 20 ms once
        // idle for a second (the FIFO holds fifoSeconds, far more than the back-off).
        idleLoops = any ? 0 : std::min(idleLoops + 1, 1000);
        if (!any)
            std::this_thread::sleep_for(std::chrono::milliseconds(idleLoops > 500 ? 20 : 2));
    }
}

void CaptureEngine::handleSlot(int64_t pos, int n, int ch, double rate, bool gap, bool stop, const float* const* data)
{
    if (stop)
    {
        run_ = Run{}; // a run still unconfirmed at the stop was too short (a click on play, a scrub)
        return;
    }
    if (n <= 0 || ch <= 0 || rate <= 0)
        return;
    const bool contiguous = run_.active && !gap && pos == run_.end && ch == run_.ch && rate == run_.rate;
    if (!contiguous)
    {
        run_ = Run{};
        run_.active = true;
        run_.start = run_.end = pos;
        run_.ch = ch;
        run_.rate = rate;
    }
    if (run_.confirmed)
    {
        commit(pos, n, data, ch, rate);
        run_.end += n;
        return;
    }
    run_.held.resize(static_cast<size_t>(ch));
    for (int c = 0; c < ch; ++c)
        run_.held[static_cast<size_t>(c)].insert(run_.held[static_cast<size_t>(c)].end(), data[c], data[c] + n);
    run_.end += n;
    const auto confirmFrames = static_cast<int64_t>(std::llround(cfg_.confirmSeconds * rate));
    if (run_.end - run_.start >= confirmFrames)
    {
        run_.confirmed = true;
        std::array<const float*, kMaxChannels> p{};
        for (int c = 0; c < ch; ++c)
            p[static_cast<size_t>(c)] = run_.held[static_cast<size_t>(c)].data();
        commit(run_.start, static_cast<int>(run_.end - run_.start), p.data(), ch, rate);
        run_.held.clear();
    }
}

void CaptureEngine::commit(int64_t absPos, int n, const float* const* data, int ch, double rate)
{
    std::lock_guard<CheckedMutex> lk(mu_);
    if (load_ || loading_.load())
        return; // never write (or create, i.e. truncate) a file a pending restore refers to
    if (storeRateLocked_ != 0.0 && storeRateLocked_ != rate)
        return; // the capture belongs to another rate (status: rateMismatch)
    const auto maxFrames = static_cast<int64_t>(cfg_.maxTimelineSeconds * rate);
    if (!originSet_)
    {
        // The first capture of a session fixes the timeline origin: 0, unless this playback starts past
        // half the capture window (a project with a large start offset): then a quarter window before
        // it, in whole seconds, so the song fits the window instead of falling outside it.
        int64_t o = 0;
        if (absPos > maxFrames / 2)
        {
            const auto sr = static_cast<int64_t>(std::llround(rate));
            o = std::max<int64_t>(0, absPos - maxFrames / 4);
            o = sr > 0 ? o / sr * sr : o;
        }
        origin_.store(o, std::memory_order_release);
        originSet_ = true;
    }
    const int64_t origin = origin_.load(std::memory_order_relaxed);
    const int64_t pos = absPos - origin; // capture samples from here on
    const int64_t a = std::max<int64_t>(pos, 0), b = std::min<int64_t>(pos + n, maxFrames);
    // Outside the window: past its end, or before a non-zero origin (a pre-roll before timeline 0 is
    // normal and never reported).
    const bool clipped = (a > pos && origin > 0) || b < pos + n;
    if (clipped && (!outOfRange_ || absPos == run_.start)) // where the playback left the window
        outOfRangeAt_ = a > pos ? absPos : origin + std::max(b, pos);
    if (clipped != outOfRange_)
    {
        outOfRange_ = clipped;
        generation_.fetch_add(1);
    }
    if (a >= b)
        return;
    if (!store_.isOpen())
    {
        const int sch = storeChannels_ > 0 ? storeChannels_ : std::min(ch, CaptureStore::kMaxChannels);
        if (store_.create(dir_, rate, sch) != CaptureStore::OpenResult::Ok)
        {
            storeFailed_ = true;
            generation_.fetch_add(1);
            return;
        }
        storeFailed_ = false;
        storeChannels_ = sch;
        storeRateLocked_ = rate;
        storeRate_.store(rate);
        if (chunkFrames_ <= 0)
            chunkFrames_ = std::max<int64_t>(1, cfg_.fingerprintChunkFrames);
        fp_.clear(); // a new file: every fingerprint is taken again
        dirtyChunks_.clear();
    }
    const int sch = store_.channels();
    std::array<const float*, kMaxChannels> live{};
    const auto at = [&](int64_t x) {
        for (int c = 0; c < ch; ++c)
            live[static_cast<size_t>(c)] = data[c] + (x - pos);
        return live.data();
    };

    // Already captured: change detection against the stored samples, in kCompareFrames units. The
    // false-recapture guard (Config::changeGraceSeconds / changePersistSeconds): differences in the first
    // grace seconds of the run are ignored; a difference re-captures only once it persisted for
    // changePersistSeconds of consecutive units, and a matching unit discards a shorter one.
    auto& chg = run_.change;
    const int64_t graceEnd = run_.start - origin + static_cast<int64_t>(std::llround(cfg_.changeGraceSeconds * rate));
    const auto persistFrames = std::max<int64_t>(1, static_cast<int64_t>(std::llround(cfg_.changePersistSeconds * rate)));
    const IntervalSet covered = coverage_.intersect(a, b);
    for (const auto& [x0, x1] : covered.intervals())
    {
        for (int64_t u = x0; u < x1;)
        {
            const int64_t u0 = std::max(u, std::min(graceEnd, x1)), u1 = std::min(x1, u0 + kCompareFrames);
            u = u1;
            if (u0 >= u1)
                continue; // inside the grace window
            const int m = static_cast<int>(u1 - u0);
            cmpScratch_.resize(static_cast<size_t>(sch));
            std::array<float*, kMaxChannels> sp{};
            for (int c = 0; c < sch; ++c)
            {
                cmpScratch_[static_cast<size_t>(c)].resize(static_cast<size_t>(m));
                sp[static_cast<size_t>(c)] = cmpScratch_[static_cast<size_t>(c)].data();
            }
            if (!store_.read(u0, m, sp.data(), sch))
                continue;
            const float* const* in = at(u0);
            double diff2 = 0.0, ref2 = 0.0;
            for (int c = 0; c < sch; ++c)
                for (int i = 0; i < m; ++i)
                {
                    const double d = static_cast<double>(mappedLive(in, ch, sch, c, i)) - sp[static_cast<size_t>(c)][i];
                    diff2 += d * d;
                    ref2 += static_cast<double>(sp[static_cast<size_t>(c)][i]) * sp[static_cast<size_t>(c)][i];
                }
            if (!differs(diff2, ref2, static_cast<double>(m) * sch, cfg_.toleranceAbs, cfg_.toleranceRel))
            {
                chg = Run::Change{}; // the same audio (float noise at most): a shorter difference was transient
                continue;
            }
            if (chg.active && (u0 != chg.end || ch != chg.ch))
                chg = Run::Change{};
            if (!chg.active)
            {
                chg.active = true;
                chg.start = chg.end = u0;
                chg.ch = ch;
            }
            if (chg.confirmed)
            {
                markChangedLocked(u0, u1, in, ch);
                chg.end = u1;
                continue;
            }
            chg.held.resize(static_cast<size_t>(ch));
            for (int c = 0; c < ch; ++c)
                chg.held[static_cast<size_t>(c)].insert(chg.held[static_cast<size_t>(c)].end(), in[c], in[c] + m);
            chg.end = u1;
            if (chg.end - chg.start >= persistFrames)
            {
                // A persistent difference: the user re-recorded / comped this span. Re-capture it (from
                // where the difference began), stop playing the stale render there, re-analyse (edits
                // rebind by the existing rules).
                std::array<const float*, kMaxChannels> hp{};
                for (int c = 0; c < ch; ++c)
                    hp[static_cast<size_t>(c)] = chg.held[static_cast<size_t>(c)].data();
                markChangedLocked(chg.start, chg.end, hp.data(), ch);
                chg.confirmed = true;
                chg.held.clear();
            }
        }
    }

    // new audio
    IntervalSet fresh;
    fresh.add(a, b);
    fresh.subtract(covered);
    for (const auto& [x0, x1] : fresh.intervals())
    {
        if (!store_.write(x0, at(x0), ch, static_cast<int>(x1 - x0)))
        {
            storeFailed_ = true;
            continue;
        }
        coverage_.add(x0, x1);
        missing_.subtract(x0, x1);
        markDirtyLocked(x0, x1);
        newFrames_ += x1 - x0;
        manifestDirty_ = true;
        lastCommit_ = std::chrono::steady_clock::now();
    }
    if (!fresh.empty())
    {
        chg = Run::Change{}; // uncaptured frames break a pending difference
        generation_.fetch_add(1);
    }
}

void CaptureEngine::markChangedLocked(int64_t x0, int64_t x1, const float* const* in, int ch)
{
    if (!store_.write(x0, in, ch, static_cast<int>(x1 - x0)))
    {
        storeFailed_ = true;
        return;
    }
    markDirtyLocked(x0, x1);
    manifestDirty_ = true;
    changed_.add(x0, x1);
    valid_.subtract(x0, x1);
    for (auto& s : snapshots_)
        s.invalidated.add(x0, x1);
    refreshDue_ = true;
    ++changes_;
    lastCommit_ = std::chrono::steady_clock::now();
    publishMapLocked();
}

void CaptureEngine::markDirtyLocked(int64_t x0, int64_t x1)
{
    if (chunkFrames_ <= 0 || x1 <= x0)
        return;
    dirtyChunks_.add(x0 / chunkFrames_, (x1 - 1) / chunkFrames_ + 1);
}

void CaptureEngine::maybeRefresh()
{
    SourceDesc desc;
    bool giveAccess = false;
    std::vector<uint8_t> manifest;
    bool pushManifest = false;
    {
        std::lock_guard<CheckedMutex> lk(mu_);
        if (!store_.isOpen() || coverage_.empty())
            return;
        const auto now = std::chrono::steady_clock::now();
        const double idleSec = std::chrono::duration<double>(now - lastCommit_).count();
        const bool idle = idleSec >= cfg_.idleRefreshSeconds;
        // While a long first pass plays, the threshold grows with the capture (every re-analysis reads
        // the whole capture): total work stays linear in the song length instead of quadratic.
        const auto refreshFrames = std::max(static_cast<int64_t>(cfg_.refreshSeconds * storeRateLocked_), coverage_.total() / 8);
        // a request covers what is captured now (a stale request never fires later, mid-pass)
        const bool force = forceRefresh_.exchange(false) && (refreshDue_ || newFrames_ > 0);
        const bool due = (refreshDue_ || newFrames_ > 0) && (idle || force || newFrames_ >= refreshFrames);
        if (manifestDirty_ && (due || idle))
        {
            manifest = manifestLocked();
            manifestDirty_ = false;
            pushManifest = true;
        }
        if (due)
        {
            desc = descOf(storeRateLocked_, store_.channels(), coverage_.end());
            IntervalSet handed = coverage_;
            handed.subtract(valid_);
            pending_.add(handed);
            publishMapLocked();
            newFrames_ = 0;
            refreshDue_ = false;
            giveAccess = !accessGiven_;
            accessGiven_ = true;
        }
        else if (!pushManifest)
            return;
    }
    // core calls outside the engine lock (the core's read path takes it)
    if (pushManifest)
        core_->setSessionBlob(std::move(manifest));
    if (desc.length <= 0)
        return;
    core_->sourceCreated(desc); // the new length / format
    if (giveAccess)
        core_->sampleAccessChanged(kSourceId, true, reader_);
    else
        core_->refreshSource(kSourceId);
}

bool CaptureEngine::readForCore(int64_t start, int64_t n, float* const* out, int channels)
{
    std::lock_guard<CheckedMutex> lk(mu_);
    if (start == 0 && n > 0 && out != nullptr && channels > 0)
    {
        // A core read of the whole capture begins: remember what was captured now. Writes after this
        // only add coverage (not part of this read) or change spans (recorded as invalidated).
        if (snapshots_.size() >= 4)
            snapshots_.erase(snapshots_.begin());
        ReadSnapshot s;
        s.key = out[0];
        s.coverage = coverage_;
        snapshots_.push_back(std::move(s));
        IntervalSet handed = coverage_;
        handed.subtract(valid_);
        pending_.add(handed);
        publishMapLocked();
    }
    return store_.read(start, n, out, channels);
}

void CaptureEngine::syncMapFromCore()
{
    const auto an = core_->analysisFor(kModId);
    const SourceStatus st = core_->sourceStatus(kSourceId);
    std::lock_guard<CheckedMutex> lk(mu_);
    generation_.fetch_add(1);
    if (st.state == AnalysisState::Failed && !pending_.empty())
    {
        pending_.clear(); // nothing will arrive: offline bounces stop waiting
        publishMapLocked();
    }
    if (!an || !an->audio || an->audio == mapAudio_)
        return;
    const float* key = an->audio->data.empty() || an->audio->data[0].empty() ? nullptr : an->audio->data[0].data();
    // the newest snapshot with this key (a freed buffer's address can be reused by a later read)
    auto rit = std::find_if(snapshots_.rbegin(), snapshots_.rend(), [&](const ReadSnapshot& s) { return key != nullptr && s.key == key; });
    mapAudio_ = an->audio;
    valid_.clear();
    if (rit != snapshots_.rend())
    {
        auto it = std::prev(rit.base());
        valid_ = it->coverage;
        valid_.subtract(it->invalidated);
        valid_.clipTo(0, static_cast<int64_t>(an->audio->frames()));
        pending_.subtract(it->coverage);
        snapshots_.erase(snapshots_.begin(), it + 1);
    }
    changed_.subtract(valid_);
    publishMapLocked();
}

void CaptureEngine::publishMapLocked()
{
    auto m = std::make_unique<PlaybackMap>();
    m->audio = mapAudio_;
    m->valid = valid_.intervals();
    m->pending = pending_.intervals();
    map_.publish(std::move(m));
    map_.reclaim();
    generation_.fetch_add(1);
}

std::vector<uint8_t> CaptureEngine::manifestLocked()
{
    CaptureManifest m;
    m.sampleRate = storeRateLocked_;
    m.channels = storeChannels_ > 0 ? storeChannels_ : 1;
    m.coverage = coverage_;
    m.coverage.add(missing_); // never forget a reference only because its audio is missing right now
    m.origin = origin_.load();
    if (m.sampleRate <= 0)
        return {};
    if (chunkFrames_ > 0)
    {
        // Fingerprints: the content of coverage ∩ chunk in the file. Re-taken only for chunks written
        // since; a chunk that still has missing audio keeps the fingerprint it was restored with (0, "never
        // matches", if none), so a later restore never trusts audio this session did not capture.
        const int64_t C = chunkFrames_;
        std::vector<std::pair<int64_t, uint64_t>> out;
        std::vector<std::vector<float>> scratch;
        int64_t last = -1;
        for (const auto& [s0, s1] : m.coverage.intervals())
            for (int64_t k = std::max(last + 1, s0 / C); k <= (s1 - 1) / C; ++k)
            {
                last = k;
                auto it = std::lower_bound(fp_.begin(), fp_.end(), k, [](const std::pair<int64_t, uint64_t>& x, int64_t v) { return x.first < v; });
                const bool has = it != fp_.end() && it->first == k;
                const uint64_t existing = has ? it->second : 0;
                uint64_t h = existing;
                if (missing_.overlaps(k * C, (k + 1) * C))
                    h = existing;
                else if ((dirtyChunks_.overlaps(k, k + 1) || !has) && store_.isOpen())
                    h = fingerprintOf(store_, m.coverage.intersect(k * C, (k + 1) * C), scratch);
                out.emplace_back(k, h);
            }
        fp_ = std::move(out);
        dirtyChunks_.clear();
        m.chunkFrames = C;
        m.fingerprints = fp_;
    }
    return m.encode();
}

// ---------------------------------------------------------------------------------------------
// persistence

std::vector<uint8_t> CaptureEngine::getState()
{
    std::vector<uint8_t> manifest;
    {
        std::lock_guard<CheckedMutex> lk(mu_);
        manifest = manifestLocked();
        manifestDirty_ = false;
    }
    core_->setSessionBlob(std::move(manifest));
    return core_->store();
}

RestoreReport CaptureEngine::setState(const uint8_t* data, size_t size)
{
    // Stop the core reading the current store before it is replaced.
    core_->sampleAccessChanged(kSourceId, false, nullptr);
    RestoreReport rep = core_->restore(data, size, RestoreMapping{});
    if (!rep.applied)
    {
        // decode failure: the live session (edits and capture) stays as it was
        bool access = false;
        {
            std::lock_guard<CheckedMutex> lk(mu_);
            access = accessGiven_;
        }
        if (access)
            core_->sampleAccessChanged(kSourceId, true, reader_);
        coreChanged_.store(true);
        generation_.fetch_add(1);
        return rep;
    }
    CaptureManifest man;
    const bool hasMan = CaptureManifest::decode(core_->sessionBlob(), man);
    const auto restoredKey = core_->sessionKey();
    {
        std::lock_guard<std::mutex> fl(fifoMu_); // the worker is not inside handleSlot / commit
        std::lock_guard<CheckedMutex> lk(mu_);
        if (fifo_)
        {
            std::array<const float*, kMaxChannels> planes{};
            while (fifo_->front(planes) != nullptr) // audio of the previous session: dropped
                fifo_->pop();
        }
        run_ = Run{};
        store_.close();
        coverage_.clear();
        missing_.clear();
        changed_.clear();
        valid_.clear();
        pending_.clear();
        snapshots_.clear();
        mapAudio_.reset();
        accessGiven_ = false;
        storeFailed_ = forked_ = false;
        storeChannels_ = 0;
        storeRateLocked_ = 0.0;
        storeRate_.store(0.0);
        newFrames_ = 0;
        refreshDue_ = manifestDirty_ = false;
        origin_.store(0);
        originSet_ = outOfRange_ = false;
        outOfRangeAt_ = 0;
        chunkFrames_ = 0;
        fp_.clear();
        dirtyChunks_.clear();
        load_.reset();
        ++loadEpoch_;
        if (restoredKey)
            key_ = *restoredKey;
        dir_ = cfg_.capturesRoot / sessionKeyHex(key_);
        if (hasMan)
        {
            storeRateLocked_ = man.sampleRate; // the edits' timeline belongs to this rate
            storeChannels_ = man.channels;
            storeRate_.store(man.sampleRate);
            origin_.store(man.origin);
            originSet_ = true;
            chunkFrames_ = man.chunkFrames > 0 ? man.chunkFrames : std::max<int64_t>(1, cfg_.fingerprintChunkFrames);
            if (man.chunkFrames > 0)
                fp_ = man.fingerprints;
            // Until the worker has opened (forked, if another instance holds it) and verified the file,
            // the references count as missing; offline bounces wait for them (pending).
            missing_ = man.coverage;
            pending_ = man.coverage;
            load_ = LoadJob{loadEpoch_, man, dir_};
        }
        loading_.store(hasMan);
        publishMapLocked();
    }
    if (!hasMan)
        core_->setSessionBlob({});
    core_->sourceCreated(descOf(0.0, 1, 0));
    core_->sourceContentChanged(kSourceId); // the previous capture's samples / analysis are gone
    coreChanged_.store(true);
    generation_.fetch_add(1);
    return rep;
}

void CaptureEngine::runLoad()
{
    // A restore's file work, on the worker and outside every engine lock: open (or fork: clonefile, a
    // copy only where cloning is unavailable), then verify each chunk's fingerprint.
    std::optional<LoadJob> job;
    {
        std::lock_guard<CheckedMutex> lk(mu_);
        if (!load_)
            return;
        job = load_;
    }
    if (cfg_.loadDelayForTest.count() > 0)
    {
        const auto until = std::chrono::steady_clock::now() + cfg_.loadDelayForTest;
        while (std::chrono::steady_clock::now() < until && !stopping_.load())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const CaptureManifest& man = job->man;
    CaptureStore st;
    std::filesystem::path dir = job->dir;
    std::array<uint8_t, 16> newKey{};
    bool forked = false;
    auto r = st.open(dir, man.sampleRate, man.channels);
    if (r == CaptureStore::OpenResult::Locked)
    {
        // Another instance has this session open (a duplicated track / pasted settings): fork it so the
        // two never write one capture. APFS clones are instant and share blocks until written.
        newKey = randomKey();
        const auto newDir = cfg_.capturesRoot / sessionKeyHex(newKey);
        std::error_code ec;
        std::filesystem::create_directories(newDir, ec);
        const auto src = dir / CaptureStore::kFileName, dst = newDir / CaptureStore::kFileName;
        if (::clonefile(src.c_str(), dst.c_str(), 0) != 0)
        {
            std::filesystem::remove(dst, ec);
            std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec);
        }
        dir = newDir;
        forked = true;
        r = st.open(dir, man.sampleRate, man.channels);
    }
    IntervalSet cov;
    if (r == CaptureStore::OpenResult::Ok)
    {
        cov = man.coverage;
        cov.clipTo(0, st.frames());
        if (man.chunkFrames > 0)
        {
            // Another project sharing this session key may have rewritten the file: a chunk whose content
            // no longer matches is missing (re-captured on the next pass; edits kept).
            std::vector<std::vector<float>> scratch;
            const int64_t C = man.chunkFrames;
            for (const auto& [k, h] : man.fingerprints)
            {
                if (stopping_.load())
                {
                    st.close();
                    if (forked)
                    {
                        std::error_code ec;
                        std::filesystem::remove_all(dir, ec); // shutting down mid-load: no orphan fork
                    }
                    return;
                }
                if (fingerprintOf(st, man.coverage.intersect(k * C, (k + 1) * C), scratch) != h)
                    cov.subtract(k * C, (k + 1) * C);
            }
        }
    }
    else
        st.close(); // missing / unreadable: a new capture file is made by the next pass

    SourceDesc desc = descOf(0.0, 1, 0);
    bool access = false;
    std::vector<uint8_t> manifest;
    std::array<uint8_t, 16> key{};
    {
        std::lock_guard<CheckedMutex> lk(mu_);
        if (!load_ || load_->epoch != job->epoch)
        {
            // superseded by another restore: close, and remove a fork made for it (never an orphan)
            st.close();
            if (forked)
            {
                std::error_code ec;
                std::filesystem::remove_all(dir, ec);
            }
            return;
        }
        load_.reset();
        store_.swap(st);
        if (forked)
        {
            key_ = newKey;
            dir_ = dir;
            forked_ = true;
        }
        coverage_ = cov;
        missing_ = man.coverage;
        missing_.subtract(coverage_);
        pending_ = coverage_;
        if (!coverage_.empty())
        {
            desc = descOf(man.sampleRate, man.channels, coverage_.end());
            accessGiven_ = true;
            access = true;
        }
        manifest = manifestLocked();
        key = key_;
        loading_.store(false);
        publishMapLocked();
    }
    if (forked)
        core_->setSessionKey(key);
    core_->setSessionBlob(std::move(manifest));
    core_->sourceCreated(desc);
    core_->sourceContentChanged(kSourceId);
    if (access)
        core_->sampleAccessChanged(kSourceId, true, reader_);
    coreChanged_.store(true);
    generation_.fetch_add(1);
}

// ---------------------------------------------------------------------------------------------
// queries

void CaptureEngine::tick()
{
    core_->tick();
}

CaptureStatus CaptureEngine::status() const
{
    CaptureStatus out;
    const SourceStatus st = core_->sourceStatus(kSourceId);
    out.analysis = st.state;
    out.progress = st.progress;
    out.droppedBlocks = dropped_.load();
    out.liveOverrides = liveOverrides_.load();
    std::lock_guard<CheckedMutex> lk(mu_);
    out.loading = loading_.load();
    out.captured = !coverage_.empty();
    out.filesMissing = !out.loading && !missing_.empty();
    out.timelineOrigin = origin_.load();
    out.outOfRange = outOfRange_;
    out.outOfRangeAt = outOfRangeAt_;
    {
        const double r = storeRateLocked_ > 0 ? storeRateLocked_ : hostRate_.load();
        out.windowFrames = static_cast<int64_t>(cfg_.maxTimelineSeconds * (r > 0 ? r : 48000.0));
    }
    out.storeFailed = storeFailed_;
    out.forked = forked_;
    out.sampleRate = storeRateLocked_;
    const double host = hostRate_.load();
    out.rateMismatch = storeRateLocked_ != 0.0 && host != 0.0 && host != storeRateLocked_;
    out.changes = changes_;
    out.captureDir = dir_.string();
    for (const auto& [a, b] : coverage_.intervals())
    {
        CaptureSpan s;
        s.start = a;
        s.end = b;
        if (changed_.overlaps(a, b))
            s.state = SpanState::Changed;
        else if (valid_.contains(a, b))
            s.state = SpanState::Ready;
        else if (pending_.overlaps(a, b) || valid_.overlaps(a, b))
            s.state = SpanState::Analysing;
        else
            s.state = SpanState::Captured;
        out.spans.push_back(s);
    }
    return out;
}

std::array<uint8_t, 16> CaptureEngine::sessionKey() const
{
    std::lock_guard<CheckedMutex> lk(mu_);
    return key_;
}

std::filesystem::path CaptureEngine::captureDir() const
{
    std::lock_guard<CheckedMutex> lk(mu_);
    return dir_;
}

IntervalSet CaptureEngine::playableSpans() const
{
    std::lock_guard<CheckedMutex> lk(mu_);
    return valid_;
}

bool CaptureEngine::waitUntilSettled(std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        bool fifoEmpty = true;
        {
            std::lock_guard<std::mutex> fl(fifoMu_);
            fifoEmpty = !fifo_ || fifo_->empty();
        }
        bool settled = false;
        if (fifoEmpty && !loading_.load() && core_->waitForAnalysisIdle(std::chrono::milliseconds(0)) && !coreChanged_.load())
        {
            std::lock_guard<CheckedMutex> lk(mu_);
            IntervalSet notPlayable = coverage_;
            notPlayable.subtract(valid_);
            settled = !refreshDue_ && newFrames_ == 0 && pending_.empty() && changed_.empty() && notPlayable.empty();
        }
        if (settled)
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

bool CaptureEngine::waitUntilCaptured(std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        {
            // the worker holds fifoMu_ while it handles slots: empty under the lock means all handled
            std::lock_guard<std::mutex> fl(fifoMu_);
            if ((!fifo_ || fifo_->empty()) && !loading_.load())
                return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

bool CaptureEngine::waitUntilLoaded(std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (loading_.load())
    {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

void CaptureEngine::pauseWorkerForTest(bool paused)
{
    pauseReq_.store(paused);
    if (paused)
        while (!pauseAck_.load())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    else
        while (pauseAck_.load())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
}
} // namespace hvda::plugin
