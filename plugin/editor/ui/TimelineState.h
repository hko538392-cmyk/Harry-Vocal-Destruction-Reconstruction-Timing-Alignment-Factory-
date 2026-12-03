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

/// `s` zoomed by `factor` (> 1 zooms in) around `anchor`.
///
/// Anchor contract:
///  * When the anchor-preserving view (the anchor kept at the same fraction of the view, so at the same
///    pixel) fits inside [lo, hi], the result is exactly that view: the anchor moves by at most 1 px.
///  * When that view would poke out of [lo, hi] (zooming out near an end of the extent), it is shifted by the
///    minimum that brings it back inside, so the anchor may move on screen, but it always stays visible
///    (the result always contains `anchor` when the input view did).
///  * The span is first clamped to [minSpan, maxSpan]; a span wider than [lo, hi] is placed at `lo`.
inline TimelineState zoomedAround(const TimelineState& s, double factor, int64_t anchor, int64_t minSpan, int64_t maxSpan,
                                  int64_t lo, int64_t hi)
{
    TimelineState r = s;
    const double span = static_cast<double>(s.span());
    const double frac = std::clamp((static_cast<double>(anchor - s.viewStart)) / std::max(1.0, span), 0.0, 1.0);
    const double newSpan = std::clamp(span / std::max(1e-6, factor), static_cast<double>(minSpan), static_cast<double>(maxSpan));
    const int64_t width = static_cast<int64_t>(std::llround(newSpan));
    r.viewStart = static_cast<int64_t>(std::llround(static_cast<double>(anchor) - frac * newSpan));
    r.viewEnd = r.viewStart + width;
    if (r.viewEnd > hi) // minimal shift left ...
    {
        r.viewStart -= r.viewEnd - hi;
        r.viewEnd = hi;
    }
    if (r.viewStart < lo) // ... then right (wins when the span is wider than the extent)
    {
        r.viewStart = lo;
        r.viewEnd = lo + width;
    }
    // keep the anchor on screen
    if (anchor >= s.viewStart && anchor <= s.viewEnd)
    {
        if (anchor < r.viewStart)
        {
            r.viewEnd -= r.viewStart - anchor;
            r.viewStart = anchor;
        }
        else if (anchor > r.viewEnd)
        {
            r.viewStart += anchor - r.viewEnd;
            r.viewEnd = anchor;
        }
    }
    return r;
}
} // namespace hvda::ui
