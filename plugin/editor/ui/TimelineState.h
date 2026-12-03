#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace hvda::ui
{
/// The view shared by both modes (Stack and Pitch): the visible span and the edit cursor, in timeline
/// samples (source samples + the track's offset on the host timeline).
struct TimelineState
{
    int64_t viewStart = 0, viewEnd = 480000, cursor = 0;

    int64_t span() const { return viewEnd - viewStart; }
    friend bool operator==(const TimelineState& a, const TimelineState& b)
    {
        return a.viewStart == b.viewStart && a.viewEnd == b.viewEnd && a.cursor == b.cursor;
    }
};

/// Sample <-> pixel mapping of one TimelineState over the horizontal pixel span [x0, x1).
struct TimeAxis
{
    int64_t viewStart = 0, viewEnd = 1;
    double x0 = 0.0, x1 = 1.0;

    double pixelsPerSample() const { return (x1 - x0) / static_cast<double>(std::max<int64_t>(1, viewEnd - viewStart)); }
    double samplesPerPixel() const { return 1.0 / pixelsPerSample(); }
    double sampleToX(int64_t s) const { return x0 + static_cast<double>(s - viewStart) * pixelsPerSample(); }
    int64_t xToSample(double x) const { return viewStart + static_cast<int64_t>(std::llround((x - x0) * samplesPerPixel())); }
};

/// `s` zoomed by `factor` (> 1 zooms in) keeping `anchor` at the same fraction of the view, so the
/// anchor stays at the same pixel. The span is clamped to [minSpan, maxSpan]; the view is then shifted
/// to stay inside [lo, hi] when the span allows it.
inline TimelineState zoomedAround(const TimelineState& s, double factor, int64_t anchor, int64_t minSpan, int64_t maxSpan,
                                  int64_t lo, int64_t hi)
{
    TimelineState r = s;
    const double span = static_cast<double>(s.span());
    const double frac = std::clamp((static_cast<double>(anchor - s.viewStart)) / std::max(1.0, span), 0.0, 1.0);
    const double newSpan = std::clamp(span / std::max(1e-6, factor), static_cast<double>(minSpan), static_cast<double>(maxSpan));
    r.viewStart = static_cast<int64_t>(std::llround(static_cast<double>(anchor) - frac * newSpan));
    r.viewEnd = r.viewStart + static_cast<int64_t>(std::llround(newSpan));
    // keep the zoom anchored: only shift to stay in range when that does not move the anchor off-screen
    if (r.viewStart < lo && r.viewEnd - lo <= maxSpan)
    {
        const int64_t d = lo - r.viewStart;
        r.viewStart += d;
        r.viewEnd += d;
    }
    if (r.viewEnd > hi && r.viewStart - (r.viewEnd - hi) >= lo)
    {
        const int64_t d = r.viewEnd - hi;
        r.viewStart -= d;
        r.viewEnd -= d;
    }
    return r;
}
} // namespace hvda::ui
