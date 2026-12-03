#include <hvda/plugin/PlaybackCore.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace hvda::plugin
{
void RegionRenderer::prepare(int maxBlock, int outChannels)
{
    (void)outChannels;
    maxBlock_ = std::max(1, maxBlock);
    capacity_ = maxBlock_ * kMaxRatio + 8;
    scratch_.assign(kMaxChannels, std::vector<float>(static_cast<size_t>(capacity_), 0.0f));
    ptrs_.assign(kMaxChannels, nullptr);
    for (int c = 0; c < kMaxChannels; ++c)
        ptrs_[static_cast<size_t>(c)] = scratch_[static_cast<size_t>(c)].data();
}

std::pair<int64_t, int64_t> RegionRenderer::sourceRangeFor(const RegionTiming& t, double srcRate, int64_t blockStart, int n)
{
    const int64_t a = std::max(blockStart, t.playbackStart), b = std::min(blockStart + n, t.playbackEnd);
    if (a >= b || srcRate <= 0 || t.hostRate <= 0)
        return {0, 0};
    if (srcRate == t.hostRate)
    {
        const int64_t off = std::llround(t.modStartSec * srcRate) - t.playbackStart;
        return {a + off, b + off};
    }
    const double ratio = srcRate / t.hostRate;
    const double s0 = t.modStartSec * srcRate + static_cast<double>(a - t.playbackStart) * ratio;
    const double s1 = t.modStartSec * srcRate + static_cast<double>(b - 1 - t.playbackStart) * ratio;
    return {static_cast<int64_t>(std::floor(s0)) - 1, static_cast<int64_t>(std::floor(s1)) + 3};
}

void RegionRenderer::readSource(const ModRender& mr, int64_t pos, int n, int ch, bool original) noexcept
{
    if (!original)
    {
        mr.cache->read(pos, ptrs_.data(), ch, n);
        return;
    }
    // A/B audition: the unprocessed source.
    const AudioBuffer& a = *mr.audio;
    const int64_t len = static_cast<int64_t>(a.frames());
    for (int c = 0; c < ch; ++c)
    {
        float* d = ptrs_[static_cast<size_t>(c)];
        if (c >= static_cast<int>(a.data.size()))
        {
            std::memset(d, 0, static_cast<size_t>(n) * sizeof(float));
            continue;
        }
        const float* src = a.data[static_cast<size_t>(c)].data();
        for (int i = 0; i < n; ++i)
        {
            const int64_t p = pos + i;
            d[i] = (p >= 0 && p < len) ? src[p] : 0.0f;
        }
    }
}

bool RegionRenderer::render(const ModHandle& mod, const RegionTiming& t, int64_t blockStart, int n, float* const* out,
                            int outChannels, bool add, bool original) noexcept
{
    if (n <= 0 || out == nullptr || outChannels <= 0 || n > maxBlock_ || capacity_ == 0)
        return false;
    const int64_t a = std::max(blockStart, t.playbackStart), b = std::min(blockStart + n, t.playbackEnd);
    if (a >= b)
        return true; // region not in this block
    auto g = mod.acquire();
    if (!g || !g->cache)
        return false;
    const ModRender& mr = *g.get();
    const double srcRate = mr.cache->sampleRate();
    const int srcCh = std::min(mr.cache->channels(), kMaxChannels);
    if (srcRate <= 0 || t.hostRate <= 0 || srcCh <= 0)
        return false;
    const double ratio = srcRate / t.hostRate;
    if (ratio > kMaxRatio)
        return false;

    // Writes `m` output frames from scratch-derived values; `value(c, i)` gives source-channel c, frame i.
    const auto emit = [&](int64_t hostPos, int m, auto&& value) {
        const int off = static_cast<int>(hostPos - blockStart);
        for (int oc = 0; oc < outChannels; ++oc)
        {
            float* d = out[oc];
            if (d == nullptr)
                continue;
            d += off;
            for (int i = 0; i < m; ++i)
            {
                float v;
                if (srcCh == outChannels)
                    v = value(oc, i);
                else if (srcCh == 1)
                    v = value(0, i);
                else if (outChannels == 1)
                {
                    float sum = 0.0f;
                    for (int c = 0; c < srcCh; ++c)
                        sum += value(c, i);
                    v = sum / static_cast<float>(srcCh);
                }
                else
                    v = oc < srcCh ? value(oc, i) : 0.0f;
                d[i] = add ? d[i] + v : v;
            }
        }
    };

    if (srcRate == t.hostRate)
    {
        const int64_t off = std::llround(t.modStartSec * srcRate) - t.playbackStart;
        const int m = static_cast<int>(b - a);
        readSource(mr, a + off, m, srcCh, original);
        emit(a, m, [&](int c, int i) { return ptrs_[static_cast<size_t>(c)][i]; });
        return true;
    }

    // Rate conversion, in chunks that fit the scratch buffer.
    const double base = t.modStartSec * srcRate;
    const int maxOut = std::max(1, static_cast<int>(std::floor(static_cast<double>(capacity_ - 8) / std::max(ratio, 1e-9))));
    for (int64_t h = a; h < b;)
    {
        const int m = static_cast<int>(std::min<int64_t>(b - h, maxOut));
        const double s0 = base + static_cast<double>(h - t.playbackStart) * ratio;
        const double s1 = base + static_cast<double>(h + m - 1 - t.playbackStart) * ratio;
        const int64_t first = static_cast<int64_t>(std::floor(s0)) - 1;
        const int count = static_cast<int>(static_cast<int64_t>(std::floor(s1)) + 3 - first);
        if (count > capacity_)
            return false;
        readSource(mr, first, count, srcCh, original);
        emit(h, m, [&](int c, int i) {
            const double sp = base + static_cast<double>(h + i - t.playbackStart) * ratio;
            const double fl = std::floor(sp);
            const float fr = static_cast<float>(sp - fl);
            const int k = static_cast<int>(static_cast<int64_t>(fl) - first); // index of x0
            const float* x = ptrs_[static_cast<size_t>(c)];
            const float xm1 = x[k - 1], x0 = x[k], x1 = x[k + 1], x2 = x[k + 2];
            // Catmull-Rom cubic between x0 and x1.
            const float c1 = 0.5f * (x1 - xm1);
            const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
            const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
            return ((c3 * fr + c2) * fr + c1) * fr + x0;
        });
        h += m;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// PlaybackBlockProcessor

void PlaybackBlockProcessor::prepare(int maxBlock, int outChannels, size_t maxRegions)
{
    renderer_.prepare(maxBlock, outChannels);
    regions_.clear();
    regions_.reserve(maxRegions);
}

void PlaybackBlockProcessor::renderLocked(bool original, bool applyMix, int64_t blockStart, int n, float* const* out, int outChannels) noexcept
{
    for (const BlockRegion& r : regions_)
        if (r.mod && (!applyMix || r.mod->audible()))
            renderer_.render(*r.mod, r.timing, blockStart, n, out, outChannels, true, original);
}

PlaybackBlockProcessor::Result PlaybackBlockProcessor::process(ControllerCore& core, ProcessingLock& lock, RegionSource& regions,
                                                               bool realtime, int64_t blockStart, int n, float* const* out,
                                                               int outChannels, std::chrono::milliseconds offlineTimeout) noexcept
{
    for (int c = 0; c < outChannels; ++c)
        std::memset(out[c], 0, static_cast<size_t>(std::max(0, n)) * sizeof(float));
    if (n <= 0)
        return Result::Rendered;

    if (realtime)
    {
        // Model edits hold the write side; never block the audio thread on them.
        if (!lock.tryEnterRead())
            return Result::Locked;
        regions_.clear();
        regions.collect(regions_);
        renderLocked(core.auditionOriginal(), true, blockStart, n, out, outChannels);
        regions_.clear(); // drop the handle references inside the lock
        lock.exitRead();
        return Result::Rendered;
    }

    // Offline: wait outside the lock, verify under it; repeat until ready, failed or out of time.
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + offlineTimeout;
    const auto rangeOf = [&](const BlockRegion& r) {
        return RegionRenderer::sourceRangeFor(r.timing, r.sourceRate, blockStart, n);
    };
    bool failed = false;
    std::vector<BlockRegion> pending; // swapped with regions_ (no allocation, nothing can throw)
    for (;;)
    {
        lock.enterRead();
        regions_.clear();
        regions.collect(regions_);
        bool ready = true;
        if (!failed)
            for (const BlockRegion& r : regions_)
            {
                const auto [s, e] = rangeOf(r);
                if (r.mod && e > s && !core.waitForRender(*r.mod, s, e, std::chrono::milliseconds(0)))
                {
                    ready = false;
                    break;
                }
            }
        if (ready || failed)
        {
            // offline: A/B and mute/solo are monitoring aids for the realtime path only; a bounce is always
            // the processed audio of every region
            renderLocked(false, false, blockStart, n, out, outChannels);
            regions_.clear();
            lock.exitRead();
            break;
        }
        pending.swap(regions_); // the handles stay valid while we wait without the lock
        lock.exitRead();
        for (const BlockRegion& r : pending)
        {
            const auto [s, e] = rangeOf(r);
            if (!r.mod || e <= s)
                continue;
            const auto now = Clock::now();
            if (now >= deadline
                || !core.waitForRender(*r.mod, s, e, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)))
            {
                failed = true;
                break;
            }
        }
        pending.clear();
        pending.swap(regions_);
    }
    if (failed)
    {
        core.noteOfflineRenderFailure();
        return Result::WaitFailed;
    }
    return Result::Rendered;
}
} // namespace hvda::plugin
