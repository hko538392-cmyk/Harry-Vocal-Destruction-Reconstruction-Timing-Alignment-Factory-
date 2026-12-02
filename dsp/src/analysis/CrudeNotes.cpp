#include <hvda/analysis/CrudeNotes.h>

#include <algorithm>
#include <cmath>

namespace hvda
{
namespace
{
constexpr double kMedianSec = 0.200;
constexpr double kRefSec = 0.300;
constexpr float kSplitCents = 80.0f;
constexpr int kSplitFrames = 4;
constexpr int kMinNoteFrames = 8;
constexpr int kMinKeepFrames = 3;

float median(std::vector<float> v)
{
    const size_t mid = v.size() / 2;
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(mid), v.end());
    return v[mid];
}

bool shiftable(SegmentClass c) { return c == SegmentClass::Voiced || c == SegmentClass::Creak; }

struct Vf
{
    int64_t pos;
    float cents;
};

void notesInRun(const std::vector<Vf>& f, const SampleRange& run, int hop, double sr, std::vector<CrudeNote>& out)
{
    const int n = static_cast<int>(f.size());
    if (n < kMinKeepFrames) return;
    const int half = std::max(1, static_cast<int>(std::lround(kMedianSec * sr / hop / 2.0)));
    const int refLen = std::max(1, static_cast<int>(std::lround(kRefSec * sr / hop)));

    std::vector<float> traj(static_cast<size_t>(n));
    for (int j = 0; j < n; ++j)
    {
        std::vector<float> w;
        for (int k = std::max(0, j - half); k <= std::min(n - 1, j + half); ++k) w.push_back(f[static_cast<size_t>(k)].cents);
        traj[static_cast<size_t>(j)] = median(std::move(w));
    }

    std::vector<int> starts = {0}; // first frame index of each group
    int begin = 0;
    for (int j = 1; j < n; ++j)
    {
        if (j - begin < kMinNoteFrames) continue;
        std::vector<float> r(traj.begin() + std::max(begin, j - refLen), traj.begin() + j);
        const float ref = median(std::move(r));
        bool split = j + kSplitFrames <= n;
        for (int k = j; split && k < j + kSplitFrames; ++k)
            split = std::fabs(traj[static_cast<size_t>(k)] - ref) > kSplitCents;
        if (split)
        {
            starts.push_back(j);
            begin = j;
        }
    }
    if (starts.size() > 1 && n - starts.back() < kMinKeepFrames) starts.pop_back(); // short tail joins the previous note

    for (size_t g = 0; g < starts.size(); ++g)
    {
        const int a = starts[g];
        const int b = g + 1 < starts.size() ? starts[g + 1] : n; // exclusive
        std::vector<float> c;
        for (int k = a; k < b; ++k) c.push_back(f[static_cast<size_t>(k)].cents);
        CrudeNote note;
        note.range.start = g == 0 ? run.start : (f[static_cast<size_t>(a - 1)].pos + f[static_cast<size_t>(a)].pos) / 2;
        note.range.end = g + 1 < starts.size() ? (f[static_cast<size_t>(b - 1)].pos + f[static_cast<size_t>(b)].pos) / 2 : run.end;
        note.centreCents = median(std::move(c));
        out.push_back(note);
    }
}
} // namespace

std::vector<CrudeNote> crudeNotes(const PitchTrack& track, const std::vector<Segment>& segments)
{
    std::vector<CrudeNote> notes;
    if (track.frames.empty() || track.hop <= 0 || track.sampleRate <= 0.0) return notes;

    std::vector<SampleRange> runs;
    for (const Segment& s : segments)
    {
        if (!shiftable(s.cls) || s.end <= s.start) continue;
        if (!runs.empty() && s.start <= runs.back().end) runs.back().end = std::max(runs.back().end, s.end);
        else runs.push_back({s.start, s.end});
    }

    for (const SampleRange& run : runs)
    {
        auto it = std::lower_bound(track.frames.begin(), track.frames.end(), run.start,
                                   [](const PitchFrame& fr, int64_t p) { return fr.samplePos < p; });
        std::vector<Vf> f;
        for (; it != track.frames.end() && it->samplePos < run.end; ++it)
            if (it->voiced && it->hz > 0.0f)
                f.push_back({it->samplePos, static_cast<float>(1200.0 * std::log2(static_cast<double>(it->hz) / 440.0))});
        notesInRun(f, run, track.hop, track.sampleRate, notes);
    }
    return notes;
}
} // namespace hvda
