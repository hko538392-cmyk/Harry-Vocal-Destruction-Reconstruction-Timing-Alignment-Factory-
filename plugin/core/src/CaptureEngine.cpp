#include <hvda/plugin/CaptureEngine.h>

#include <hvda/persist/SessionMirror.h>
#include <hvda/render/RenderCache.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>

namespace hvda::plugin
{
// ---------------------------------------------------------------------------------------------
// FIFO: single producer (audio thread), single consumer (capture worker). Preallocated; push / pop
// are a few atomic loads / stores and memcpy.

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
    };

    CaptureFifo(int slots, int maxFrames, int channels)
        : slots_(std::max(2, slots)), maxFrames_(std::max(1, maxFrames)), channels_(std::clamp(channels, 1, CaptureEngine::kMaxChannels)),
          hdr_(static_cast<size_t>(slots_)),
          data_(static_cast<size_t>(slots_) * static_cast<size_t>(maxFrames_) * static_cast<size_t>(channels_), 0.0f)
    {
    }

    int channels() const noexcept { return channels_; }
    int maxFrames() const noexcept { return maxFrames_; }

    bool push(const Header& h, const float* const* in) noexcept
    {
        const uint64_t w = w_.load(std::memory_order_relaxed);
        if (w - r_.load(std::memory_order_acquire) >= static_cast<uint64_t>(slots_))
            return false;
        const size_t i = static_cast<size_t>(w % static_cast<uint64_t>(slots_));
        Header& d = hdr_[i];
        d = h;
        d.ch = std::min(h.ch, channels_);
        d.n = std::min(h.n, maxFrames_);
        for (int c = 0; c < d.ch && d.n > 0; ++c)
            std::memcpy(plane(i, c), in[c], static_cast<size_t>(d.n) * sizeof(float));
        w_.store(w + 1, std::memory_order_release);
        return true;
    }

    /// Consumer: the oldest slot (valid until pop()), or null.
    const Header* front(std::array<const float*, CaptureEngine::kMaxChannels>& planes) noexcept
    {
        const uint64_t r = r_.load(std::memory_order_relaxed);
        if (r == w_.load(std::memory_order_acquire))
            return nullptr;
        const size_t i = static_cast<size_t>(r % static_cast<uint64_t>(slots_));
        for (int c = 0; c < channels_; ++c)
            planes[static_cast<size_t>(c)] = plane(i, c);
        return &hdr_[i];
    }
    void pop() noexcept { r_.store(r_.load(std::memory_order_relaxed) + 1, std::memory_order_release); }
    bool empty() const noexcept { return r_.load() == w_.load(); }

private:
    float* plane(size_t slot, int c) noexcept
    {
        return data_.data() + (slot * static_cast<size_t>(channels_) + static_cast<size_t>(c)) * static_cast<size_t>(maxFrames_);
    }

    const int slots_, maxFrames_, channels_;
    std::vector<Header> hdr_;
    std::vector<float> data_;
    std::atomic<uint64_t> w_{0}, r_{0};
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
constexpr uint32_t kManifestVersion = 1;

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
    return v;
}

bool CaptureManifest::decode(const std::vector<uint8_t>& bytes, CaptureManifest& out)
{
    if (bytes.size() < 36 || std::memcmp(bytes.data(), "HVLG", 4) != 0)
        return false;
    const uint8_t* p = bytes.data() + 4;
    if (get64(p) != kManifestVersion)
        return false;
    CaptureManifest m;
    const uint64_t rb = get64(p + 8);
    std::memcpy(&m.sampleRate, &rb, sizeof rb);
    m.channels = static_cast<int>(get64(p + 16));
    const uint64_t count = get64(p + 24);
    if (count > (bytes.size() - 36) / 16 || bytes.size() != 36 + count * 16)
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
    out = std::move(m);
    return true;
}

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
    const int slots = static_cast<int>(std::ceil(cfg_.fifoSeconds * std::max(1.0, sampleRate) / maxBlock_)) + 4;
    auto fifo = std::make_unique<CaptureFifo>(slots, maxBlock_, channels_);
    scratch_.assign(kMaxChannels, std::vector<float>(static_cast<size_t>(maxBlock_), 0.0f));
    for (int c = 0; c < kMaxChannels; ++c)
        scratchPtrs_[static_cast<size_t>(c)] = scratch_[static_cast<size_t>(c)].data();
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
        renderOutput(sub.data(), ch, m, pos, realtime);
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
    if (realtime && core_->auditionOriginal())
        return; // A/B: the original is the live input
    if (!realtime)
        offlineWaitFor(pos, pos + n);
    auto mg = map_.acquire();
    if (!mg || !mg->audio || mg->valid.empty())
        return;
    auto rg = handle_->acquire();
    if (!rg || !rg->cache || !rg->analysis || rg->audio.get() != mg->audio.get())
        return; // the core's current samples are not the ones the map describes
    if (realtime && !handle_->audible())
    {
        for (int c = 0; c < ch; ++c)
            std::memset(io[c], 0, static_cast<size_t>(n) * sizeof(float));
        return;
    }
    const auto& v = mg->valid;
    auto it = std::lower_bound(v.begin(), v.end(), pos, [](const IntervalSet::Interval& x, int64_t p) { return x.second <= p; });
    const int cch = std::clamp(rg->cache->channels(), 1, kMaxChannels);
    for (; it != v.end() && it->first < pos + n; ++it)
    {
        const int64_t a = std::max(pos, it->first), b = std::min(pos + n, it->second);
        if (a >= b)
            continue;
        const int m = static_cast<int>(b - a), off = static_cast<int>(a - pos);
        rg->cache->read(a, scratchPtrs_.data(), cch, m);
        for (int oc = 0; oc < ch; ++oc)
        {
            float* d = io[oc] + off;
            if (cch == ch)
                std::memcpy(d, scratchPtrs_[static_cast<size_t>(oc)], static_cast<size_t>(m) * sizeof(float));
            else if (cch == 1)
                std::memcpy(d, scratchPtrs_[0], static_cast<size_t>(m) * sizeof(float));
            else if (ch == 1)
                for (int i = 0; i < m; ++i)
                {
                    float s = 0.0f;
                    for (int c = 0; c < cch; ++c)
                        s += scratchPtrs_[static_cast<size_t>(c)][i];
                    d[i] = s / static_cast<float>(cch);
                }
            else if (oc < cch)
                std::memcpy(d, scratchPtrs_[static_cast<size_t>(oc)], static_cast<size_t>(m) * sizeof(float));
            else
                std::memset(d, 0, static_cast<size_t>(m) * sizeof(float));
        }
    }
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

void CaptureEngine::commit(int64_t pos, int n, const float* const* data, int ch, double rate)
{
    const auto maxFrames = static_cast<int64_t>(cfg_.maxTimelineSeconds * rate);
    const int64_t a = std::max<int64_t>(pos, 0), b = std::min<int64_t>(pos + n, maxFrames);
    if (a >= b)
        return;
    std::lock_guard<CheckedMutex> lk(mu_);
    if (storeRateLocked_ != 0.0 && storeRateLocked_ != rate)
        return; // the capture belongs to another rate (status: rateMismatch)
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
    }
    const int sch = store_.channels();
    std::array<const float*, kMaxChannels> live{};
    const auto at = [&](int64_t x) {
        for (int c = 0; c < ch; ++c)
            live[static_cast<size_t>(c)] = data[c] + (x - pos);
        return live.data();
    };

    // already captured: change detection against the stored samples
    const IntervalSet covered = coverage_.intersect(a, b);
    for (const auto& [x0, x1] : covered.intervals())
    {
        const int m = static_cast<int>(x1 - x0);
        cmpScratch_.resize(static_cast<size_t>(sch));
        std::array<float*, kMaxChannels> sp{};
        for (int c = 0; c < sch; ++c)
        {
            cmpScratch_[static_cast<size_t>(c)].resize(static_cast<size_t>(m));
            sp[static_cast<size_t>(c)] = cmpScratch_[static_cast<size_t>(c)].data();
        }
        if (!store_.read(x0, m, sp.data(), sch))
            continue;
        const float* const* in = at(x0);
        double diff2 = 0.0, ref2 = 0.0;
        for (int c = 0; c < sch; ++c)
            for (int i = 0; i < m; ++i)
            {
                // the live input mapped to the store's channels, as CaptureStore::write maps it
                float v;
                if (ch == sch)
                    v = in[c][i];
                else if (ch == 1)
                    v = in[0][i];
                else if (sch == 1)
                {
                    float s = 0.0f;
                    for (int k = 0; k < ch; ++k)
                        s += in[k][i];
                    v = s / static_cast<float>(ch);
                }
                else
                    v = c < ch ? in[c][i] : 0.0f;
                const double st = sp[static_cast<size_t>(c)][i];
                diff2 += (v - st) * (v - st);
                ref2 += st * st;
            }
        const double count = static_cast<double>(m) * sch;
        const double rmsDiff = std::sqrt(diff2 / count), rmsRef = std::sqrt(ref2 / count);
        if (rmsDiff <= std::max(static_cast<double>(cfg_.toleranceAbs), static_cast<double>(cfg_.toleranceRel) * rmsRef))
            continue; // the same audio (float noise at most): nothing to do
        // The user re-recorded / comped this span: re-capture it on this pass, stop playing the stale
        // render there, re-analyse (edits rebind by the existing rules).
        if (!store_.write(x0, in, ch, m))
        {
            storeFailed_ = true;
            continue;
        }
        changed_.add(x0, x1);
        valid_.subtract(x0, x1);
        for (auto& s : snapshots_)
            s.invalidated.add(x0, x1);
        refreshDue_ = true;
        ++changes_;
        lastCommit_ = std::chrono::steady_clock::now();
        publishMapLocked();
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
        newFrames_ += x1 - x0;
        manifestDirty_ = true;
        lastCommit_ = std::chrono::steady_clock::now();
    }
    if (!fresh.empty())
        generation_.fetch_add(1);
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
        const bool force = (refreshDue_ || newFrames_ > 0) && forceRefresh_.exchange(false);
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

std::vector<uint8_t> CaptureEngine::manifestLocked() const
{
    CaptureManifest m;
    m.sampleRate = storeRateLocked_;
    m.channels = storeChannels_ > 0 ? storeChannels_ : 1;
    m.coverage = coverage_;
    m.coverage.add(missing_); // never forget a reference only because its audio is missing right now
    if (m.sampleRate <= 0)
        return {};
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
    bool access = false;
    SourceDesc desc = descOf(0.0, 1, 0);
    bool setKey = false;
    std::array<uint8_t, 16> key{};
    std::vector<uint8_t> manifestBytes;
    if (rep.applied)
    {
        CaptureManifest man;
        const bool hasMan = CaptureManifest::decode(core_->sessionBlob(), man);
        const auto restoredKey = core_->sessionKey();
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
        if (restoredKey)
            key_ = *restoredKey;
        dir_ = cfg_.capturesRoot / sessionKeyHex(key_);
        if (hasMan)
        {
            storeRateLocked_ = man.sampleRate; // the edits' timeline belongs to this rate
            storeChannels_ = man.channels;
            storeRate_.store(man.sampleRate);
            auto r = store_.open(dir_, man.sampleRate, man.channels);
            if (r == CaptureStore::OpenResult::Locked)
            {
                // Another instance has this session open (a duplicated track / pasted settings): fork it so
                // the two never write one capture.
                const auto newKey = randomKey();
                const auto newDir = cfg_.capturesRoot / sessionKeyHex(newKey);
                std::error_code ec;
                std::filesystem::create_directories(newDir, ec);
                std::filesystem::copy_file(dir_ / CaptureStore::kFileName, newDir / CaptureStore::kFileName,
                                           std::filesystem::copy_options::overwrite_existing, ec);
                key_ = newKey;
                dir_ = newDir;
                forked_ = true;
                setKey = true;
                r = store_.open(dir_, man.sampleRate, man.channels);
            }
            if (r == CaptureStore::OpenResult::Ok)
            {
                coverage_ = man.coverage;
                coverage_.clipTo(0, store_.frames());
            }
            else
                store_.close(); // missing / unreadable: a new capture file is made by the next pass
            missing_ = man.coverage;
            missing_.subtract(coverage_);
            if (!coverage_.empty())
            {
                desc = descOf(man.sampleRate, man.channels, coverage_.end());
                pending_ = coverage_; // offline bounces wait for this to be analysed
                accessGiven_ = true;
                access = true;
            }
            manifestBytes = manifestLocked();
        }
        key = key_;
        mapAudio_.reset();
        publishMapLocked();
    }
    if (setKey)
        core_->setSessionKey(key);
    if (rep.applied)
    {
        core_->setSessionBlob(std::move(manifestBytes));
        core_->sourceCreated(desc);
        core_->sourceContentChanged(kSourceId); // the previous capture's samples / analysis are gone
        if (access)
            core_->sampleAccessChanged(kSourceId, true, reader_);
    }
    else
    {
        // decode failure: the live session (edits and capture) stays as it was
        std::lock_guard<CheckedMutex> lk(mu_);
        access = accessGiven_;
    }
    if (!rep.applied && access)
        core_->sampleAccessChanged(kSourceId, true, reader_);
    coreChanged_.store(true);
    generation_.fetch_add(1);
    return rep;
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
    std::lock_guard<CheckedMutex> lk(mu_);
    out.captured = !coverage_.empty();
    out.filesMissing = !missing_.empty();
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
        if (fifoEmpty && core_->waitForAnalysisIdle(std::chrono::milliseconds(0)) && !coreChanged_.load())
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
            if (!fifo_ || fifo_->empty())
                return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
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
