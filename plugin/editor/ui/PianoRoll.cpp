#include "PianoRoll.h"

#include "Theme.h"
#include "Workspace.h"

#include <algorithm>
#include <cmath>

namespace hvda::ui
{
namespace
{
bool isBlackKey(int midi)
{
    const int pc = ((midi % 12) + 12) % 12;
    return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
}
} // namespace

PianoRoll::PianoRoll(Workspace& w) : ws_(w)
{
    setOpaque(true);
}

PitchAxis PianoRoll::axis() const
{
    PitchAxis a;
    a.lowCents = low_;
    a.highCents = high_;
    a.y0 = 0.0f;
    a.y1 = static_cast<float>(getHeight());
    return a;
}

void PianoRoll::refit()
{
    const TrackModel* t = ws_.find(ws_.focusedTrack());
    if (t == nullptr || !t->view || t->view->notes.empty())
        return;
    const float lo = std::floor((t->view->minCents - 300.0f) / 100.0f) * 100.0f;
    const float hi = std::ceil((t->view->maxCents + 300.0f) / 100.0f) * 100.0f;
    low_ = lo;
    high_ = std::max(hi, lo + 1500.0f);
    repaint();
}

void PianoRoll::scrollPitch(float amount)
{
    const float range = high_ - low_;
    const float d = amount * range * 0.5f;
    low_ += d;
    high_ += d;
    repaint();
}

int PianoRoll::noteAt(juce::Point<float> p) const
{
    const TrackModel* t = ws_.find(ws_.focusedTrack());
    if (t == nullptr || !t->view)
        return -1;
    const TimeAxis tm = ws_.timeMap();
    const PitchAxis ax = axis();
    const auto& notes = t->view->notes;
    for (size_t i = 0; i < notes.size(); ++i)
    {
        const NoteView& n = notes[i];
        const float off = (drag_.note == static_cast<int>(i)) ? drag_.baseOffset + drag_.deltaCents : t->editedCentsOffset(n.range);
        auto g = blobGeometry(n, off, tm, t->snap.timelineOffset, ax, t->view->refRms);
        auto r = g.bounds;
        if (r.getHeight() < 8.0f)
            r = r.withSizeKeepingCentre(r.getWidth(), 8.0f);
        if (r.expanded(1.0f).contains(p))
            return static_cast<int>(i);
    }
    return -1;
}

void PianoRoll::mouseDown(const juce::MouseEvent& e)
{
    const TrackModel* t = ws_.find(ws_.focusedTrack());
    if (t == nullptr)
        return;
    ws_.selectTrack(t->snap.id);
    const int idx = (e.position.x >= Workspace::kGutter) ? noteAt(e.position) : -1;
    if (idx >= 0)
    {
        const NoteView& n = t->view->notes[static_cast<size_t>(idx)];
        ws_.selectNote(n.range);
        drag_ = {idx, t->editedCentsOffset(n.range), 0.0f, false};
    }
    else
    {
        drag_ = {};
        ws_.selectNote(std::nullopt);
        if (e.position.x >= Workspace::kGutter)
        {
            const TimeAxis tm = ws_.timeMap();
            ws_.setCursor(std::max<int64_t>(0, tm.xToSample(e.position.x)));
        }
    }
    repaint();
}

void PianoRoll::mouseDrag(const juce::MouseEvent& e)
{
    if (drag_.note < 0)
    {
        const TimeAxis tm = ws_.timeMap();
        ws_.setCursor(std::max<int64_t>(0, tm.xToSample(std::clamp<double>(e.position.x, tm.x0, tm.x1))));
        return;
    }
    const PitchAxis ax = axis();
    const float dy = static_cast<float>(e.getDistanceFromDragStartY());
    drag_.deltaCents = -dy / ax.pixelsPerCent();
    drag_.moved = drag_.moved || std::abs(dy) >= 3.0f;
    if (!drag_.moved)
        drag_.deltaCents = 0.0f;
    repaint();
}

void PianoRoll::mouseUp(const juce::MouseEvent&)
{
    const TrackModel* t = ws_.find(ws_.focusedTrack());
    const Drag d = drag_;
    drag_ = {};
    if (t != nullptr && t->view && d.note >= 0 && d.moved && std::abs(d.deltaCents) >= 1.0f)
    {
        const NoteView& n = t->view->notes[static_cast<size_t>(d.note)];
        ws_.setNotePitchOffset(t->snap.id, n.range, std::round(d.baseOffset + d.deltaCents));
    }
    repaint();
}

void PianoRoll::mouseDoubleClick(const juce::MouseEvent& e)
{
    const TrackModel* t = ws_.find(ws_.focusedTrack());
    if (t == nullptr || !t->view)
        return;
    const int idx = noteAt(e.position);
    if (idx < 0)
        return;
    const NoteView& n = t->view->notes[static_cast<size_t>(idx)];
    if (t->editedCentsOffset(n.range) != 0.0f)
        ws_.setNotePitchOffset(t->snap.id, n.range, 0.0f);
}

void PianoRoll::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    ws_.wheel(e, w, true);
}

void PianoRoll::paintScale(juce::Graphics& g, const PitchAxis& ax) const
{
    const int g0 = Workspace::kGutter;
    const int midiLo = static_cast<int>(std::floor(69.0 + ax.lowCents / 100.0)) - 1;
    const int midiHi = static_cast<int>(std::ceil(69.0 + ax.highCents / 100.0)) + 1;
    const float semi = ax.semitonePx();
    for (int m = midiLo; m <= midiHi; ++m)
    {
        const float c = static_cast<float>(m - 69) * 100.0f;
        const float yTop = ax.centsToY(c + 50.0f), yBot = ax.centsToY(c - 50.0f);
        if (yBot < 0 || yTop > ax.y1)
            continue;
        const bool black = isBlackKey(m);
        // time-area row shading
        g.setColour(black ? Theme::lane.darker(0.25f) : Theme::laneAlt);
        g.fillRect(static_cast<float>(g0), yTop, static_cast<float>(getWidth() - g0), yBot - yTop);
        // key
        g.setColour(black ? juce::Colour(0xff1d2129) : juce::Colour(0xffd9dde6));
        g.fillRect(0.0f, yTop, static_cast<float>(g0), yBot - yTop);
        g.setColour(Theme::bg);
        g.drawHorizontalLine(juce::roundToInt(yBot), 0.0f, static_cast<float>(g0));
        const bool isC = ((m % 12) + 12) % 12 == 0;
        if (isC || semi >= 18.0f)
        {
            g.setColour(black ? Theme::textDim : juce::Colour(0xff3a4150));
            g.setFont(Theme::font(Theme::FontRole::Label));
            g.drawText(Theme::noteName(c), 4, juce::roundToInt(yTop), g0 - 8, juce::roundToInt(std::max(1.0f, yBot - yTop)),
                       juce::Justification::centredRight, false);
        }
        if (isC)
        {
            g.setColour(Theme::gridMajor);
            g.drawHorizontalLine(juce::roundToInt(yBot), static_cast<float>(g0), static_cast<float>(getWidth()));
        }
    }
    g.setColour(Theme::hairline);
    g.drawVerticalLine(g0 - 1, 0.0f, static_cast<float>(getHeight()));
}

void PianoRoll::paintCurves(juce::Graphics& g, const TrackModel& t, const PitchAxis& ax, const TimeAxis& tm) const
{
    const auto& view = *t.view;
    const int64_t off = t.snap.timelineOffset;
    const int64_t v0 = tm.xToSample(tm.x0) - off, v1 = tm.xToSample(tm.x1) - off;
    auto nit = std::lower_bound(view.notes.begin(), view.notes.end(), v0, [](const NoteView& n, int64_t v) { return n.range.end < v; });
    juce::Path path;
    const int64_t gap = static_cast<int64_t>(view.hop) * 3;
    for (; nit != view.notes.end() && nit->range.start <= v1; ++nit)
    {
        const size_t ni = static_cast<size_t>(nit - view.notes.begin());
        const float offC = (drag_.note == static_cast<int>(ni)) ? drag_.baseOffset + drag_.deltaCents : t.editedCentsOffset(nit->range);
        auto cit = std::lower_bound(view.curve.begin(), view.curve.end(), nit->range.start,
                                    [](const CurvePoint& p, int64_t v) { return p.pos < v; });
        float lastX = -1e9f;
        int64_t lastPos = -1;
        bool open = false;
        for (; cit != view.curve.end() && cit->pos < nit->range.end; ++cit)
        {
            const float x = static_cast<float>(tm.sampleToX(cit->pos + off));
            if (x < tm.x0 - 2.0f || x - lastX < 1.0f)
                continue;
            if (x > tm.x1 + 2.0f)
                break;
            const float y = ax.centsToY(cit->cents + offC);
            if (!open || cit->pos - lastPos > gap)
                path.startNewSubPath(x, y);
            else
                path.lineTo(x, y);
            open = true;
            lastX = x;
            lastPos = cit->pos;
        }
    }
    g.setColour(juce::Colours::white.withAlpha(0.85f));
    g.strokePath(path, juce::PathStrokeType(1.3f));
}

void PianoRoll::paint(juce::Graphics& g)
{
    g.fillAll(Theme::lane);
    const PitchAxis ax = axis();
    paintScale(g, ax);
    const TimeAxis tm = ws_.timeMap();

    const TrackModel* focus = ws_.find(ws_.focusedTrack());
    if (focus == nullptr)
        return;

    g.saveState();
    g.reduceClipRegion(Workspace::kGutter, 0, getWidth() - Workspace::kGutter, getHeight());

    // siblings, ghosted
    if (ws_.prefs().ghostSiblings)
        for (const auto& s : ws_.tracks())
        {
            if (s.get() == focus || !s->view)
                continue;
            const int64_t off = s->snap.timelineOffset;
            const int64_t v0 = tm.xToSample(tm.x0) - off, v1 = tm.xToSample(tm.x1) - off;
            const auto& notes = s->view->notes;
            auto it = std::lower_bound(notes.begin(), notes.end(), v0, [](const NoteView& n, int64_t v) { return n.range.end < v; });
            for (; it != notes.end() && it->range.start <= v1; ++it)
                paintBlob(g, blobGeometry(*it, s->editedCentsOffset(it->range), tm, off, ax, s->view->refRms), s->colour, true, false, false);
        }

    if (!focus->view)
    {
        using S = plugin::AnalysisState;
        juce::String msg = focus->snap.state == S::Failed ? "Analysis failed for this track" : "Notes appear here as soon as analysis finishes";
        if (focus->snap.state == S::Reading || focus->snap.state == S::Analysing)
            msg = "Analysing " + juce::String(juce::roundToInt(focus->snap.progress * 100.0f)) + "%";
        g.setColour(Theme::textDim);
        g.setFont(Theme::font(Theme::FontRole::Body));
        g.drawText(msg, getLocalBounds().withTrimmedLeft(Workspace::kGutter), juce::Justification::centred, false);
        g.restoreState();
        return;
    }
    const auto& view = *focus->view;
    const int64_t off = focus->snap.timelineOffset;
    const int64_t v0 = tm.xToSample(tm.x0) - off, v1 = tm.xToSample(tm.x1) - off;
    auto it = std::lower_bound(view.notes.begin(), view.notes.end(), v0, [](const NoteView& n, int64_t v) { return n.range.end < v; });
    for (; it != view.notes.end() && it->range.start <= v1; ++it)
    {
        const size_t ni = static_cast<size_t>(it - view.notes.begin());
        const bool dragging = drag_.note == static_cast<int>(ni);
        const float offC = dragging ? drag_.baseOffset + drag_.deltaCents : focus->editedCentsOffset(it->range);
        if (offC != 0.0f)
        {
            // where the note was analysed: a faint outline under the moved blob
            auto orig = blobGeometry(*it, 0.0f, tm, off, ax, view.refRms);
            g.setColour(Theme::textFaint);
            g.drawRoundedRectangle(orig.bounds.withSizeKeepingCentre(orig.bounds.getWidth(), std::max(4.0f, orig.bounds.getHeight())), 4.0f, 1.0f);
        }
        const bool selected = ws_.selectedNote().has_value() && *ws_.selectedNote() == it->range;
        paintBlob(g, blobGeometry(*it, offC, tm, off, ax, view.refRms), focus->colour, false, selected, offC != 0.0f);
    }
    if (ws_.prefs().showPitchCurves)
        paintCurves(g, *focus, ax, tm);

    const auto& tl = ws_.timeline();
    if (tl.cursor >= tl.viewStart && tl.cursor <= tl.viewEnd)
    {
        g.setColour(Theme::accent.withAlpha(0.9f));
        g.drawVerticalLine(juce::roundToInt(static_cast<float>(tm.sampleToX(tl.cursor))), 0.0f, static_cast<float>(getHeight()));
    }
    g.restoreState();
}
} // namespace hvda::ui
