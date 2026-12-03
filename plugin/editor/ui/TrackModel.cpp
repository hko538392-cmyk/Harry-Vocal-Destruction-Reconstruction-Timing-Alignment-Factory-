#include "TrackModel.h"

#include <algorithm>
#include <cmath>

namespace hvda::ui
{
float hzToCents(float hz)
{
    return hz > 0.0f ? 1200.0f * std::log2(hz / 440.0f) : 0.0f;
}

std::shared_ptr<const PeakPyramid> PeakPyramid::build(int64_t frames, const Reader& read, const std::function<bool()>& cancelled)
{
    auto p = std::make_shared<PeakPyramid>();
    p->frames_ = frames;
    if (frames <= 0)
        return p;
    Level base;
    base.block = kBaseBlock;
    const int64_t blocks = (frames + kBaseBlock - 1) / kBaseBlock;
    base.mn.resize(static_cast<size_t>(blocks));
    base.mx.resize(static_cast<size_t>(blocks));
    constexpr int kChunk = 1 << 16; // multiple of kBaseBlock
    std::vector<float> buf(kChunk);
    for (int64_t pos = 0; pos < frames; pos += kChunk)
    {
        if (cancelled && cancelled())
            return nullptr;
        const int n = static_cast<int>(std::min<int64_t>(kChunk, frames - pos));
        if (!read(pos, n, buf.data()))
            return nullptr;
        for (int i = 0; i < n; i += kBaseBlock)
        {
            const int m = std::min(kBaseBlock, n - i);
            float lo = buf[static_cast<size_t>(i)], hi = lo;
            for (int k = 1; k < m; ++k)
            {
                lo = std::min(lo, buf[static_cast<size_t>(i + k)]);
                hi = std::max(hi, buf[static_cast<size_t>(i + k)]);
            }
            const size_t b = static_cast<size_t>((pos + i) / kBaseBlock);
            base.mn[b] = lo;
            base.mx[b] = hi;
        }
    }
    p->levels_.push_back(std::move(base));
    while (p->levels_.back().mn.size() > 64)
    {
        const Level& prev = p->levels_.back();
        Level next;
        next.block = prev.block * 4;
        const size_t n = (prev.mn.size() + 3) / 4;
        next.mn.resize(n);
        next.mx.resize(n);
        for (size_t i = 0; i < n; ++i)
        {
            float lo = prev.mn[i * 4], hi = prev.mx[i * 4];
            for (size_t k = 1; k < 4 && i * 4 + k < prev.mn.size(); ++k)
            {
                lo = std::min(lo, prev.mn[i * 4 + k]);
                hi = std::max(hi, prev.mx[i * 4 + k]);
            }
            next.mn[i] = lo;
            next.mx[i] = hi;
        }
        p->levels_.push_back(std::move(next));
    }
    return p;
}

int PeakPyramid::levelFor(double samplesPerBin) const
{
    int lv = 0;
    while (lv + 1 < static_cast<int>(levels_.size()) && static_cast<double>(levels_[static_cast<size_t>(lv + 1)].block) <= samplesPerBin)
        ++lv;
    return lv;
}

bool PeakPyramid::minmax(int64_t s0, int64_t s1, float& mn, float& mx, double samplesPerBin) const
{
    s0 = std::max<int64_t>(0, s0);
    s1 = std::min(frames_, s1);
    if (s1 <= s0 || levels_.empty())
        return false;
    const Level& l = levels_[static_cast<size_t>(levelFor(samplesPerBin))];
    const int64_t b0 = s0 / l.block;
    const int64_t b1 = std::min<int64_t>(static_cast<int64_t>(l.mn.size()) - 1, (s1 - 1) / l.block);
    float lo = l.mn[static_cast<size_t>(b0)], hi = l.mx[static_cast<size_t>(b0)];
    for (int64_t b = b0 + 1; b <= b1; ++b)
    {
        lo = std::min(lo, l.mn[static_cast<size_t>(b)]);
        hi = std::max(hi, l.mx[static_cast<size_t>(b)]);
    }
    mn = lo;
    mx = hi;
    return true;
}

std::shared_ptr<const TrackView> buildTrackView(const plugin::AnalysedSource& a, const std::function<bool()>& cancelled)
{
    auto v = std::make_shared<TrackView>();
    const AudioBuffer* audio = a.audio.get();
    float maxRms = 0.0f;
    if (audio != nullptr && audio->frames() > 0)
    {
        const int ch = std::max(1, audio->channels);
        const auto mono = [&](int64_t start, int n, float* dst) {
            for (int i = 0; i < n; ++i)
            {
                float s = 0.0f;
                for (int c = 0; c < ch && c < static_cast<int>(audio->data.size()); ++c)
                    s += audio->data[static_cast<size_t>(c)][static_cast<size_t>(start + i)];
                dst[i] = s / static_cast<float>(ch);
            }
            return true;
        };
        v->original = PeakPyramid::build(static_cast<int64_t>(audio->frames()), mono, cancelled);
        if (!v->original)
            return nullptr;
        for (const CrudeNote& n : a.notes)
        {
            NoteView nv;
            nv.range = n.range;
            nv.centreCents = n.centreCents;
            const int64_t s = std::clamp<int64_t>(n.range.start, 0, static_cast<int64_t>(audio->frames()));
            const int64_t e = std::clamp<int64_t>(n.range.end, s, static_cast<int64_t>(audio->frames()));
            double acc = 0.0;
            for (int64_t i = s; i < e; ++i)
            {
                float m = 0.0f;
                for (int c = 0; c < ch && c < static_cast<int>(audio->data.size()); ++c)
                    m += audio->data[static_cast<size_t>(c)][static_cast<size_t>(i)];
                m /= static_cast<float>(ch);
                acc += static_cast<double>(m) * static_cast<double>(m);
            }
            nv.rms = e > s ? static_cast<float>(std::sqrt(acc / static_cast<double>(e - s))) : 0.0f;
            maxRms = std::max(maxRms, nv.rms);
            v->notes.push_back(nv);
        }
    }
    v->refRms = std::max(maxRms, 1e-6f);
    v->hop = a.track.hop > 0 ? a.track.hop : 1;
    v->curve.reserve(a.track.frames.size());
    bool first = true;
    for (const PitchFrame& f : a.track.frames)
    {
        if (!f.voiced || f.hz <= 0.0f)
            continue;
        const float c = hzToCents(f.hz);
        v->curve.push_back({f.samplePos, c});
        v->minCents = first ? c : std::min(v->minCents, c);
        v->maxCents = first ? c : std::max(v->maxCents, c);
        first = false;
    }
    for (const NoteView& n : v->notes)
    {
        v->minCents = first ? n.centreCents : std::min(v->minCents, n.centreCents);
        v->maxCents = first ? n.centreCents : std::max(v->maxCents, n.centreCents);
        first = false;
    }
    return v;
}
} // namespace hvda::ui
