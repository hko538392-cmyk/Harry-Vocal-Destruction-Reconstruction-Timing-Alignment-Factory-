#include "NoteBlob.h"

#include "Theme.h"

#include <algorithm>
#include <vector>

namespace hvda::ui
{
BlobGeometry blobGeometry(const NoteView& note, float editCents, const TimeAxis& time, int64_t timelineOffset, const PitchAxis& axis,
                          float refRms)
{
    BlobGeometry b;
    const float x0 = static_cast<float>(time.sampleToX(note.range.start + timelineOffset));
    const float x1 = static_cast<float>(time.sampleToX(note.range.end + timelineOffset));
    b.centreY = axis.centsToY(note.centreCents + editCents);
    const float h = (refRms > 0.0f ? note.rms / refRms : 0.0f) * kBlobSemitonesAtRef * axis.semitonePx();
    b.bounds = juce::Rectangle<float>(x0, b.centreY - h * 0.5f, x1 - x0, h);
    return b;
}

juce::Rectangle<float> blobBodyBounds(const BlobGeometry& blob)
{
    // Thin notes stay visible: the drawn body is never below 7 px (the geometry itself stays exact).
    const auto& b = blob.bounds;
    return b.withSizeKeepingCentre(std::max(2.0f, b.getWidth()), std::max(7.0f, b.getHeight() * kBlobBodyScale));
}

namespace
{
/// Relative thickness (0..1] at `n` points along the note: the take's own envelope, smoothed.
std::vector<float> outline(const PeakPyramid* env, const SampleRange& range, int n)
{
    std::vector<float> a(static_cast<size_t>(n), 1.0f);
    const int64_t len = range.end - range.start;
    if (env != nullptr && len > 0)
    {
        float top = 1.0e-6f;
        for (int i = 0; i < n; ++i)
        {
            const int64_t s0 = range.start + len * i / n, s1 = std::max(s0 + 1, range.start + len * (i + 1) / n);
            float mn = 0.0f, mx = 0.0f;
            a[static_cast<size_t>(i)] = env->minmax(s0, s1, mn, mx, static_cast<double>(s1 - s0)) ? mx - mn : 0.0f;
            top = std::max(top, a[static_cast<size_t>(i)]);
        }
        for (auto& v : a)
            v /= top;
        for (int pass = 0; pass < 2; ++pass)
        {
            float prev = a.front();
            for (size_t i = 0; i < a.size(); ++i)
            {
                const float cur = a[i], next = a[std::min(i + 1, a.size() - 1)];
                a[i] = 0.25f * prev + 0.5f * cur + 0.25f * next;
                prev = cur;
            }
        }
    }
    for (size_t i = 0; i < a.size(); ++i)
    {
        // eased attack and release: the ends are always soft
        const float u = static_cast<float>(i) / static_cast<float>(n - 1);
        const float in = std::min(1.0f, u / 0.16f), out = std::min(1.0f, (1.0f - u) / 0.22f);
        a[i] *= (0.2f + 0.8f * in * (2.0f - in)) * (0.14f + 0.86f * out * (2.0f - out));
    }
    return a;
}

/// A smooth curve through `p` (Catmull-Rom as cubic Beziers), appended to `path`.
void curveThrough(juce::Path& path, const std::vector<juce::Point<float>>& p)
{
    for (size_t i = 0; i + 1 < p.size(); ++i)
    {
        const auto p0 = p[i == 0 ? 0 : i - 1], p1 = p[i], p2 = p[i + 1], p3 = p[std::min(i + 2, p.size() - 1)];
        path.cubicTo(p1 + (p2 - p0) / 6.0f, p2 - (p3 - p1) / 6.0f, p2);
    }
}
} // namespace

void paintBlob(juce::Graphics& g, const BlobGeometry& blob, const PeakPyramid* envelope, const SampleRange& range, juce::Colour colour,
               bool ghost, bool selected, bool edited)
{
    const auto r = blobBodyBounds(blob);
    if (!g.getClipBounds().toFloat().intersects(r.expanded(4.0f)))
        return;
    if (ghost) // a capsule outline: eight ghosted takes must not cost eight shaped ones
    {
        const auto capsule = blob.bounds.withSizeKeepingCentre(r.getWidth(), std::max(5.0f, blob.bounds.getHeight()));
        g.setColour(colour.withAlpha(0.24f));
        g.drawRoundedRectangle(capsule, std::min(capsule.getWidth(), capsule.getHeight()) * 0.5f, 1.0f);
        return;
    }
    const int n = juce::jlimit(5, 28, juce::roundToInt(r.getWidth() / 5.0f));
    const auto a = outline(envelope, range, n);
    std::vector<juce::Point<float>> top, bottom;
    top.reserve(static_cast<size_t>(n));
    bottom.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
    {
        const float x = r.getX() + r.getWidth() * static_cast<float>(i) / static_cast<float>(n - 1);
        const float h = std::max(1.2f, a[static_cast<size_t>(i)] * r.getHeight() * 0.5f);
        top.push_back({x, r.getCentreY() - h});
        bottom.push_back({x, r.getCentreY() + h});
    }
    std::reverse(bottom.begin(), bottom.end());
    juce::Path edge;
    edge.startNewSubPath(top.front());
    curveThrough(edge, top);
    juce::Path body = edge;
    body.lineTo(bottom.front());
    curveThrough(body, bottom);
    body.closeSubPath();

    // a shadow under the lower edge lifts the note off the glass
    juce::Path under;
    under.startNewSubPath(bottom.front());
    curveThrough(under, bottom);
    g.setColour(juce::Colours::black.withAlpha(0.4f));
    g.strokePath(under, juce::PathStrokeType(2.5f), juce::AffineTransform::translation(1.0f, 2.0f));
    if (selected)
    {
        g.setColour(Theme::text.withAlpha(0.22f));
        g.strokePath(body, juce::PathStrokeType(7.0f, juce::PathStrokeType::curved));
    }
    g.setColour(selected ? colour.interpolatedWith(Theme::accent, 0.6f) : colour);
    g.fillPath(body);
    g.setColour(edited ? Theme::edited : Theme::noteEdge);
    g.strokePath(edge, juce::PathStrokeType(edited ? 1.8f : 1.2f, juce::PathStrokeType::curved));
    if (selected)
    {
        g.setColour(Theme::text);
        g.strokePath(body, juce::PathStrokeType(1.2f, juce::PathStrokeType::curved));
    }
}
} // namespace hvda::ui
