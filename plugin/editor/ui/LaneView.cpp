#include "LaneView.h"

#include "Workspace.h"

#include <algorithm>
#include <cmath>

namespace hvda::ui
{
namespace
{
/// Cap on the number of bars of one waveform: a 4K lane gets wider bars, not more of them.
constexpr int kMaxBars = 560;
constexpr float kMinBarPitch = 2.4f;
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

/// The waveform as slim bars over source samples [from, to). Bar edges are fixed in source time, so the
/// bars do not shimmer while the view scrolls; every sample of a bar's span counts, so peaks are kept.
static void fillBars(juce::Graphics& g, const PeakPyramid& p, const TimeAxis& tm, int64_t off, int64_t from, int64_t to, float mid,
                     float half, float gain, juce::Colour c)
{
    const float pitch = std::max(kMinBarPitch, static_cast<float>((tm.x1 - tm.x0) / kMaxBars));
    const double bin = std::max(1.0, pitch * tm.samplesPerPixel());
    const auto first = static_cast<int64_t>(std::floor(static_cast<double>(std::max(from, tm.viewStart - off)) / bin));
    const int64_t end = std::min(to, tm.viewEnd - off);
    // whole device pixels: crisp edges, and filled many times faster than antialiased ones
    const float scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    const auto snap = [scale](float v) { return std::round(v * scale) / scale; };
    const float barW = std::max(1.0f / scale, snap(pitch * 0.66f));
    g.setColour(c);
    for (int64_t k = first; static_cast<double>(k) * bin < static_cast<double>(end); ++k)
    {
        const auto s0 = static_cast<int64_t>(std::llround(static_cast<double>(k) * bin));
        const int64_t s1 = std::max<int64_t>(s0 + 1, static_cast<int64_t>(std::llround(static_cast<double>(k + 1) * bin)));
        float mn = 0.0f, mx = 0.0f;
        if (!p.minmax(s0, s1, mn, mx, bin))
            continue;
        const float x = static_cast<float>(tm.sampleToX(s0 + off));
        const float top = mid - std::clamp(mx * gain, 0.0f, 1.0f) * half - 0.6f;
        const float bottom = mid - std::clamp(mn * gain, -1.0f, 0.0f) * half + 0.6f;
        const float y0 = snap(top);
        // one fill per bar: Quartz blits an aligned rectangle directly, but rasterises a list as one shape
        g.fillRect(juce::Rectangle<float>(snap(x), y0, barW, std::max(1.0f, snap(bottom) - y0)));
    }
}

void LaneView::paintWave(juce::Graphics& g, const TrackModel& t, const PeakPyramid& p, juce::Rectangle<int> area, juce::Colour c,
                         float gain, const PeakPyramid* over, juce::Colour overColour) const
{
    const TimeAxis tm = ws_.timeMap();
    const int64_t off = t.snap.timelineOffset;
    const float mid = static_cast<float>(area.getCentreY());
    const float half = static_cast<float>(area.getHeight()) * 0.5f - 5.0f;
    fillBars(g, p, tm, off, 0, t.snap.length, mid, half, gain, c);
    if (over == nullptr)
        return;
    // The processed audio differs from the original only inside edited notes: overlay just those spans.
    for (const NoteEdit& e : t.snap.noteEdits)
        fillBars(g, *over, tm, off, e.anchor.start, std::min(e.anchor.end, t.snap.length), mid, half, gain, overColour);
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
        g.fillRect(r.withHeight(2.0f));
        g.setColour(Theme::edited.withAlpha(0.5f));
        g.fillRect(r.withWidth(1.0f));
        g.fillRect(r.withX(r.getRight() - 1.0f).withWidth(1.0f));
        if (r.getWidth() > 44.0f && e.pitchCents != 0.0f)
        {
            const auto tag = juce::Rectangle<float>(r.getX() + 2.0f, r.getY() + 3.0f, 38.0f, 12.0f);
            g.setColour(Theme::screen);
            g.fillRoundedRectangle(tag, 2.0f);
            g.setColour(Theme::edited);
            g.setFont(Theme::din(10.0f));
            g.drawText((e.pitchCents > 0 ? "+" : "") + juce::String(juce::roundToInt(e.pitchCents)) + "c", tag,
                       juce::Justification::centred, false);
        }
    }
}

void LaneView::paint(juce::Graphics& g)
{
    const TrackModel* t = model();
    const bool selected = t != nullptr && ws_.selectedTrack() == t->snap.id;
    const juce::Colour laneBg = selected ? Theme::laneSelected : index_ % 2 == 0 ? Theme::lane : Theme::laneAlt;
    g.fillAll(laneBg);
    if (t == nullptr)
        return;
    const TimeAxis tm = ws_.timeMap();
    g.setColour(Theme::hairline);
    g.fillRect(0, getHeight() - 1, getWidth(), 1);

    const auto content = juce::Rectangle<int>(Workspace::kGutter, 0, std::max(0, static_cast<int>(tm.x1) - Workspace::kGutter), getHeight() - 1);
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
        g.setColour(t->snap.state == S::Failed ? Theme::warn : Theme::textDim);
        g.setFont(Theme::din(12.0f));
        g.drawText(msg, content, juce::Justification::centred, false);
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
    paintWave(g, *t, *t->view->original, orig, laneBg.overlaidWith(t->colour.withAlpha(expanded ? 0.55f : 1.0f)), gain,
              showOver ? t->output.get() : nullptr, laneBg.overlaidWith(Theme::edited.withAlpha(0.85f)));
    if (expanded)
    {
        g.setColour(Theme::hairline);
        g.fillRect(content.getX(), outA.getY(), content.getWidth(), 1);
        const auto& out = t->output ? t->output : t->view->original;
        paintWave(g, *t, *out, outA, t->colour, gain, nullptr, juce::Colour());
    }
    paintEdits(g, *t, content);
    g.restoreState();

    g.setFont(Theme::din(10.0f));
    g.setColour(Theme::textDim);
    if (expanded)
    {
        g.drawText("ORIGINAL", content.getX() + 2, orig.getY() + 3, 60, 12, juce::Justification::centredLeft, false);
        g.drawText("OUTPUT", content.getX() + 2, outA.getY() + 3, 60, 12, juce::Justification::centredLeft, false);
    }

    const auto& tl = ws_.timeline();
    if (tl.cursor >= tl.viewStart && tl.cursor <= tl.viewEnd)
    {
        g.setColour(Theme::text.withAlpha(0.85f));
        g.fillRect(static_cast<float>(tm.sampleToX(tl.cursor)) - 0.7f, 0.0f, 1.4f, static_cast<float>(getHeight()));
    }
}
} // namespace hvda::ui
