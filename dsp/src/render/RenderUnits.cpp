#include <hvda/render/RenderUnits.h>

#include <hvda/engine/Formant.h>
#include <hvda/engine/GrainEngine.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace hvda
{
namespace
{
bool shiftable(SegmentClass c) { return c == SegmentClass::Voiced || c == SegmentClass::Creak; }

/// Maximal runs of adjacent Voiced/Creak segments, clipped to [0, len).
std::vector<std::pair<int64_t, int64_t>> runsOf(const std::vector<Segment>& segs, int64_t len)
{
    std::vector<std::pair<int64_t, int64_t>> runs;
    for (const auto& s : segs)
    {
        if (!shiftable(s.cls))
            continue;
        const int64_t a = std::max<int64_t>(0, s.start), b = std::min(len, s.end);
        if (a >= b)
            continue;
        if (!runs.empty() && runs.back().second == a)
            runs.back().second = b;
        else
            runs.emplace_back(a, b);
    }
    return runs;
}

int64_t floorTo(int64_t v, int64_t m) { return v >= 0 ? (v / m) * m : -(((-v) + m - 1) / m) * m; }

template <class Map>
Map shifted(const Map& m, int64_t by)
{
    Map r = m;
    for (auto& k : r.cents)
        k.first -= by;
    return r;
}
} // namespace

std::vector<std::pair<int64_t, int64_t>> splitAtRunBounds(const std::vector<Segment>& segments, int64_t start,
                                                          int64_t end)
{
    std::vector<std::pair<int64_t, int64_t>> out;
    if (start >= end)
        return out;
    int64_t cur = start;
    for (const auto& [a, b] : runsOf(segments, INT64_MAX))
        for (const int64_t cut : {a, b})
            if (cut > cur && cut < end)
            {
                out.emplace_back(cur, cut);
                cur = cut;
            }
    out.emplace_back(cur, end);
    return out;
}

std::pair<int64_t, int64_t> renderContext(const RenderInputs& in, int64_t start, int64_t end)
{
    if (!in.source || !in.segments || !in.track)
        throw std::invalid_argument("renderContext: source, segments and track are required");
    const auto len = static_cast<int64_t>(in.source->frames());
    start = std::clamp<int64_t>(start, 0, len);
    end = std::clamp<int64_t>(end, start, len);
    const int64_t fWin = in.formantFftSize / 2; // formant dependence radius
    const int64_t formantHop = in.formantFftSize / 8;

    // (1) close over runs within fWin of the range, repeatedly.
    const auto runs = runsOf(*in.segments, len);
    int64_t lo = start, hi = end;
    for (bool grew = true; grew;)
    {
        grew = false;
        for (const auto& [a, b] : runs)
            if (b > lo - fWin && a < hi + fWin && (a < lo || b > hi))
            {
                lo = std::min(lo, a);
                hi = std::max(hi, b);
                grew = true;
            }
    }
    // (2) pad, (3) align the start to both hop grids.
    const auto pad = std::max<int64_t>(static_cast<int64_t>(std::ceil(kRenderPadSec * in.source->sampleRate)), fWin);
    const int64_t trackHop = in.track->hop > 0 ? in.track->hop : 1;
    const int64_t align = std::lcm(formantHop, trackHop);
    const int64_t first = std::max<int64_t>(0, floorTo(lo - pad, align));
    const int64_t last = std::min(len, hi + pad);
    return {first, std::max(first, last)};
}

void renderUnit(const RenderInputs& in, const RenderRegion& region, AudioBuffer& out)
{
    if (!in.source || !in.segments || !in.track || !in.marks)
        throw std::invalid_argument("renderUnit: incomplete inputs");
    const AudioBuffer& src = *in.source;
    const auto len = static_cast<int64_t>(src.frames());
    const int64_t start = std::clamp<int64_t>(region.start, 0, len);
    const int64_t end = std::clamp<int64_t>(region.end, start, len);
    const auto [cs, ce] = renderContext(in, start, end);

    // Pitch shift of the context [cs, ce): bit-identical to the same samples of a whole render.
    GrainEngine eng(src.sampleRate);
    AudioBuffer shiftedCtx;
    eng.process(src, *in.marks, *in.segments, in.pitch, TimeMap{}, shiftedCtx, cs, ce);

    // Formant stage over the context, in context-local coordinates (all positions minus cs; cs is on the
    // formant and track hop grids, so frames sit where they do in the whole render).
    AudioBuffer origCtx;
    origCtx.sampleRate = src.sampleRate;
    origCtx.channels = src.channels;
    origCtx.data.resize(src.data.size());
    for (size_t c = 0; c < src.data.size(); ++c)
        origCtx.data[c].assign(src.data[c].begin() + cs, src.data[c].begin() + ce);

    std::vector<Segment> segs;
    for (const auto& s : *in.segments)
    {
        if (s.end <= cs || s.start >= ce)
            continue;
        Segment l = s;
        l.start = std::max(s.start, cs) - cs;
        l.end = std::min(s.end, ce) - cs;
        segs.push_back(l);
    }
    PitchTrack track;
    track.sampleRate = in.track->sampleRate;
    track.hop = in.track->hop;
    for (const auto& f : in.track->frames)
        if (f.samplePos >= cs && f.samplePos < ce)
        {
            PitchFrame l = f;
            l.samplePos -= cs;
            track.frames.push_back(l);
        }
    FormantCorrector fc(src.sampleRate, in.formantFftSize);
    fc.apply(origCtx, shiftedCtx, track, shifted(in.pitch, cs), segs, shifted(in.formant, cs));

    // Keep the interior.
    out.sampleRate = src.sampleRate;
    out.channels = src.channels;
    out.data.resize(shiftedCtx.data.size());
    for (size_t c = 0; c < shiftedCtx.data.size(); ++c)
        out.data[c].assign(shiftedCtx.data[c].begin() + (start - cs), shiftedCtx.data[c].begin() + (end - cs));
}
} // namespace hvda
