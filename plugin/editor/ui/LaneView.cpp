#include "LaneView.h"

#include "Workspace.h"

#include <algorithm>
#include <cmath>

namespace hvda::ui
{
namespace
{
/// Cap on polygon vertex pairs per waveform (see paintWave).
constexpr int kMaxWaveColumns = 1200;
} // namespace

LaneView::LaneView(Workspace& w, size_t index) : ws_(w), index_(index)
{
    setOpaque(true);
}

TrackModel* LaneView::model() const
{
    const auto& ts = ws_.tracks();
    return index_ < ts.size() ? ts[index_].get() : nullptr;
}

void LaneView::placeCursor(const juce::MouseEvent& e)
{
    const TimeAxis tm = ws_.timeMap();
    const double x = std::clamp(static_cast<double>(e.position.x), tm.x0, tm.x1);
    ws_.setCursor(std::max<int64_t>(0, tm.xToSample(x)));
}

void LaneView::mouseDown(const juce::MouseEvent& e)
{
    if (auto* t = model())
        ws_.selectTrack(t->snap.id);
    if (e.position.x >= Workspace::kGutter)
        placeCursor(e);
}

void LaneView::mouseDrag(const juce::MouseEvent& e)
{
    placeCursor(e);
}

void LaneView::mouseDoubleClick(const juce::MouseEvent&)
{
    if (auto* t = model())
    {
        ws_.focusTrack(t->snap.id);
        ws_.setMode(Workspace::Mode::Pitch);
    }
}

void LaneView::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    ws_.wheel(e, w, false);
}

/// Fills the min/max envelope of `p` over pixel columns [xa, xb) of `area` as one closed polygon: the max
/// envelope left to right, the min envelope back. Quartz fills it in time proportional to its vertex
/// count (a 3800-column polygon costs ~5 ms at 3840 px; 1-px rectangle lists and lane-sized bitmaps were
/// 2-10x slower), so columns are merged into steps of `step` pixels once the span is wider than
/// kMaxWaveColumns; each step still covers every sample of its pixels, so peaks are kept.
static void fillEnvelope(juce::Graphics& g, const PeakPyramid& p, const TimeAxis& tm, int64_t off, int xa, int xb, float mid, float half,
                         float gain, juce::Colour c, int step)
{
    const double spp = tm.samplesPerPixel();
    juce::Path path;
    std::vector<float> bot;
    bot.reserve(static_cast<size_t>((xb - xa) / step + 2) * 2);
    bool started = false;
    for (int x = xa; x < xb; x += step)
    {
        const int64_t s0 = tm.xToSample(x) - off;
        const int64_t s1 = std::max<int64_t>(s0 + 1, tm.xToSample(std::min(x + step, xb)) - off);
        float mn = 0.0f, mx = 0.0f;
        if (!p.minmax(s0, s1, mn, mx, spp))
            continue;
        const float cx = static_cast<float>(x) + 0.5f * static_cast<float>(std::min(step, xb - x));
        const float yT = mid - std::clamp(mx * gain, -1.0f, 1.0f) * half;
        const float yB = std::max(mid - std::clamp(mn * gain, -1.0f, 1.0f) * half, yT + 1.0f);
        if (!started)
        {
            path.startNewSubPath(cx, yT);
            started = true;
        }
        else
            path.lineTo(cx, yT);
        bot.push_back(cx);
        bot.push_back(yB);
    }
    if (!started)
        return;
    for (size_t i = bot.size(); i >= 2; i -= 2)
        path.lineTo(bot[i - 2], bot[i - 1]);
    path.closeSubPath();
    g.setColour(c);
    g.fillPath(path);
}

void LaneView::paintWave(juce::Graphics& g, const TrackModel& t, const PeakPyramid& p, juce::Rectangle<int> area, juce::Colour c,
                         float gain, const PeakPyramid* over, juce::Colour overColour) const
{
    const TimeAxis tm = ws_.timeMap();
    const int64_t off = t.snap.timelineOffset;
    const int xa = std::max(static_cast<int>(tm.x0), static_cast<int>(std::floor(tm.sampleToX(off))));
    const int xb = std::min(area.getRight(), static_cast<int>(std::ceil(tm.sampleToX(off + t.snap.length))));
    if (xb <= xa)
        return;
    const float mid = static_cast<float>(area.getCentreY());
    const float half = static_cast<float>(area.getHeight()) * 0.5f - 3.0f;
    const int step = std::max(1, (xb - xa + kMaxWaveColumns - 1) / kMaxWaveColumns);
    fillEnvelope(g, p, tm, off, xa, xb, mid, half, gain, c, step);
    if (over == nullptr)
        return;
    // The processed audio differs from the original only inside edited notes: overlay just those spans.
    for (const NoteEdit& e : t.snap.noteEdits)
    {
        const int ea = std::max(xa, static_cast<int>(std::floor(tm.sampleToX(e.anchor.start + off))));
        const int eb = std::min(xb, static_cast<int>(std::ceil(tm.sampleToX(e.anchor.end + off))));
        if (eb > ea)
            fillEnvelope(g, *over, tm, off, ea, eb, mid, half, gain, overColour, std::max(1, (eb - ea + kMaxWaveColumns - 1) / kMaxWaveColumns));
    }
}

void LaneView::paintEdits(juce::Graphics& g, const TrackModel& t, juce::Rectangle<int> area) const
{
    const TimeAxis tm = ws_.timeMap();
    const int64_t off = t.snap.timelineOffset;
    for (const NoteEdit& e : t.snap.noteEdits)
    {
        if (e.pitchCents == 0.0f && e.timeOffset == 0 && e.gainDb == 0.0f && e.formantSemis == 0.0f && e.drift == 1.0f && e.modulation == 1.0f)
            continue;
        const float x0 = static_cast<float>(tm.sampleToX(e.anchor.start + off));
        const float x1 = static_cast<float>(tm.sampleToX(e.anchor.end + off));
        if (x1 < tm.x0 || x0 > tm.x1)
            continue;
        auto r = juce::Rectangle<float>(std::max(x0, static_cast<float>(tm.x0)), static_cast<float>(area.getY()),
                                        std::max(1.5f, std::min(x1, static_cast<float>(tm.x1)) - std::max(x0, static_cast<float>(tm.x0))),
                                        static_cast<float>(area.getHeight()));
        // A bar on top and hairline sides, not a translucent fill of the whole span: the processed waveform
        // is drawn in the edited colour inside it, and a full-height blend costs more than the waveform.
        g.setColour(Theme::edited.withAlpha(0.9f));
        g.fillRect(r.withHeight(3.0f));
        g.setColour(Theme::edited.withAlpha(0.5f));
        g.fillRect(r.withWidth(1.0f));
        g.fillRect(r.withX(r.getRight() - 1.0f).withWidth(1.0f));
        if (r.getWidth() > 44.0f && e.pitchCents != 0.0f)
        {
            g.setColour(Theme::edited);
            g.setFont(Theme::font(Theme::FontRole::Label));
            g.drawText((e.pitchCents > 0 ? "+" : "") + juce::String(juce::roundToInt(e.pitchCents)) + "c", r.withTrimmedTop(3.0f),
                       juce::Justification::topLeft, false);
        }
    }
}

void LaneView::paint(juce::Graphics& g)
{
    const TrackModel* t = model();
    g.fillAll(index_ % 2 == 0 ? Theme::lane : Theme::laneAlt);
    if (t == nullptr)
        return;
    const TimeAxis tm = ws_.timeMap();
    g.setColour(Theme::hairline);
    g.drawHorizontalLine(getHeight() - 1, 0.0f, static_cast<float>(getWidth()));

    // timeline extent of the take: dim outside
    const float xs = static_cast<float>(tm.sampleToX(t->snap.timelineOffset));
    const float xe = static_cast<float>(tm.sampleToX(t->snap.timelineOffset + t->snap.length));
    g.setColour(Theme::bg.withAlpha(0.5f));
    if (xs > tm.x0)
        g.fillRect(static_cast<float>(tm.x0), 0.0f, std::min(xs, static_cast<float>(tm.x1)) - static_cast<float>(tm.x0), static_cast<float>(getHeight()));
    if (xe < tm.x1)
        g.fillRect(std::max(xe, static_cast<float>(tm.x0)), 0.0f, static_cast<float>(tm.x1) - std::max(xe, static_cast<float>(tm.x0)), static_cast<float>(getHeight()));

    const auto content = juce::Rectangle<int>(Workspace::kGutter, 0, getWidth() - Workspace::kGutter, getHeight() - 1);
    const bool expanded = t->expanded;
    const juce::Rectangle<int> orig = expanded ? content.withHeight(content.getHeight() / 2) : content;
    const juce::Rectangle<int> outA = expanded ? content.withTrimmedTop(content.getHeight() / 2) : content;

    if (!t->view || !t->view->original)
    {
        // still reading / analysing: show progress, not a fake waveform
        using S = plugin::AnalysisState;
        juce::String msg = t->snap.state == S::Failed ? "Analysis failed"
                           : t->snap.state == S::Ready ? "Preparing waveform"
                                                         : "Analysing";
        const bool running = t->snap.state == S::Reading || t->snap.state == S::Analysing;
        if (running)
            msg << " " << juce::roundToInt(t->snap.progress * 100.0f) << "%";
        g.setColour(Theme::textDim);
        g.setFont(Theme::font(Theme::FontRole::Body));
        g.drawText(msg, content.withTrimmedBottom(content.getHeight() / 2), juce::Justification::centredBottom, false);
        if (running)
        {
            const float bw = std::min(280.0f, content.getWidth() * 0.5f);
            const float bx = static_cast<float>(content.getCentreX()) - bw * 0.5f;
            const float by = static_cast<float>(content.getCentreY()) + 8.0f;
            g.setColour(Theme::hairline);
            g.fillRoundedRectangle(bx, by, bw, 4.0f, 2.0f);
            g.setColour(t->colour);
            g.fillRoundedRectangle(bx, by, bw * std::clamp(t->snap.progress, 0.0f, 1.0f), 4.0f, 2.0f);
        }
        return;
    }

    float pk0 = 0.0f, pk1 = 0.0f;
    float gain = 1.0f;
    if (t->view->original->minmax(0, t->view->original->frames(), pk0, pk1, 1e12))
        gain = 1.0f / std::max(0.05f, std::max(std::abs(pk0), std::abs(pk1)));

    g.saveState();
    g.reduceClipRegion(content);
    const bool showOver = !expanded && t->output && t->output != t->view->original && !t->snap.noteEdits.empty();
    // collapsed + edited: the processed audio lies over the original so edits are visible without expanding
    // Waveforms are painted in opaque colours (pre-composited on the lane): Quartz fills solid spans several
    // times faster than it blends translucent ones, and the lane is mostly waveform.
    const juce::Colour laneBg = index_ % 2 == 0 ? Theme::lane : Theme::laneAlt;
    paintWave(g, *t, *t->view->original, orig, laneBg.overlaidWith(t->colour.withAlpha(expanded ? 0.55f : 0.8f)), gain,
              showOver ? t->output.get() : nullptr, laneBg.overlaidWith(Theme::edited.withAlpha(0.7f)));
    if (expanded)
    {
        g.setColour(Theme::hairline);
        g.drawHorizontalLine(outA.getY(), static_cast<float>(content.getX()), static_cast<float>(content.getRight()));
        const auto& out = t->output ? t->output : t->view->original;
        paintWave(g, *t, *out, outA, laneBg.overlaidWith(t->colour.withAlpha(0.85f)), gain, nullptr, juce::Colour());
    }
    paintEdits(g, *t, content);

    // notes strip
    const auto& notes = t->view->notes;
    const int64_t off = t->snap.timelineOffset;
    const int64_t v0 = tm.xToSample(tm.x0) - off, v1 = tm.xToSample(tm.x1) - off;
    auto it = std::lower_bound(notes.begin(), notes.end(), v0, [](const NoteView& n, int64_t v) { return n.range.end < v; });
    g.setColour(t->colour.withAlpha(0.9f));
    for (; it != notes.end() && it->range.start <= v1; ++it)
    {
        const float x0 = static_cast<float>(tm.sampleToX(it->range.start + off));
        const float x1 = static_cast<float>(tm.sampleToX(it->range.end + off));
        g.fillRect(x0, static_cast<float>(orig.getBottom() - 4), std::max(1.0f, x1 - x0 - 1.0f), 3.0f);
    }
    g.restoreState();

    // gutter labels
    g.setFont(Theme::font(Theme::FontRole::Label));
    g.setColour(Theme::textFaint);
    if (expanded)
    {
        g.drawText("ORIGINAL", 6, orig.getY() + 4, Workspace::kGutter - 8, 12, juce::Justification::centredLeft, false);
        g.drawText("OUTPUT", 6, outA.getY() + 4, Workspace::kGutter - 8, 12, juce::Justification::centredLeft, false);
    }
    else
        g.drawText(t->output && t->output != t->view->original && !t->snap.noteEdits.empty() ? "EDITED" : "", 6, 4,
                   Workspace::kGutter - 8, 12, juce::Justification::centredLeft, false);

    const auto& tl = ws_.timeline();
    if (tl.cursor >= tl.viewStart && tl.cursor <= tl.viewEnd)
    {
        g.setColour(Theme::accent.withAlpha(0.9f));
        g.drawVerticalLine(juce::roundToInt(static_cast<float>(tm.sampleToX(tl.cursor))), 0.0f, static_cast<float>(getHeight()));
    }
}
} // namespace hvda::ui
