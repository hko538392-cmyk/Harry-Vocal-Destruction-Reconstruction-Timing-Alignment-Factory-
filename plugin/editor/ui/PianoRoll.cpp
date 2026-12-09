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
    float lo = std::floor((t->view->minCents - 200.0f) / 100.0f) * 100.0f;
    float hi = std::ceil((t->view->maxCents + 200.0f) / 100.0f) * 100.0f;
    if (hi - lo < 900.0f) // a narrow melody sits in the middle of at least this span
    {
        lo -= std::floor((900.0f - (hi - lo)) / 200.0f) * 100.0f;
        hi = lo + 900.0f;
    }
    low_ = lo - 50.0f;
    high_ = hi + 50.0f;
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
        if (blobBodyBounds(g).expanded(1.0f).contains(p))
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
    const int midiLo = static_cast<int>(std::floor(69.0 + ax.lowCents / 100.0)) - 1;
    const int midiHi = static_cast<int>(std::ceil(69.0 + ax.highCents / 100.0)) + 1;
    const float semi = ax.semitonePx();
    const float w = static_cast<float>(getWidth());
    g.setFont(Theme::din(11.0f));
    for (int m = midiLo; m <= midiHi; ++m)
    {
        const float c = static_cast<float>(m - 69) * 100.0f;
        const float yTop = ax.centsToY(c + 50.0f), yBot = ax.centsToY(c - 50.0f);
        if (yBot < 0 || yTop > ax.y1)
            continue;
        const bool black = isBlackKey(m);
        g.setColour(black ? Theme::rowDark : Theme::rowLight);
        g.fillRect(0.0f, yTop, w, yBot - yTop);
        const bool isC = ((m % 12) + 12) % 12 == 0;
        if (isC || (!black && semi >= 12.0f))
        {
            g.setColour(isC ? Theme::textDim : Theme::textFaint);
            g.drawText(Theme::noteName(c), juce::Rectangle<float>(16.0f, yTop, 40.0f, yBot - yTop), juce::Justification::centredLeft, false);
        }
        g.setColour(isC ? Theme::gridMajor : Theme::rowDark.interpolatedWith(Theme::hairline, 0.55f));
        g.fillRect(0.0f, yBot - 0.5f, w, 1.0f);
    }
}

void PianoRoll::paintCurves(juce::Graphics& g, const TrackModel& t, const PitchAxis& ax, const TimeAxis& tm) const
{
    const auto& view = *t.view;
    const int64_t off = t.snap.timelineOffset;
    const int64_t v0 = tm.xToSample(tm.x0) - off, v1 = tm.xToSample(tm.x1) - off;
    auto nit = std::lower_bound(view.notes.begin(), view.notes.end(), v0, [](const NoteView& n, int64_t v) { return n.range.end < v; });
    juce::Path path, sung; // as it will play; and where an edited note was sung
    const int64_t gap = static_cast<int64_t>(view.hop) * 3;
    const auto trace = [&](juce::Path& into, const SampleRange& range, float offC) {
        auto cit = std::lower_bound(view.curve.begin(), view.curve.end(), range.start,
                                    [](const CurvePoint& p, int64_t v) { return p.pos < v; });
        float lastX = -1e9f;
        int64_t prevPos = -1; // of the last curve point, drawn or not: a break is a gap in the voicing
        bool open = false;
        for (; cit != view.curve.end() && cit->pos < range.end; ++cit)
        {
            if (prevPos >= 0 && cit->pos - prevPos > gap)
                open = false;
            prevPos = cit->pos;
            const float x = static_cast<float>(tm.sampleToX(cit->pos + off));
            if (x < tm.x0 - 2.0f || (open && x - lastX < 1.0f))
                continue;
            if (x > tm.x1 + 2.0f)
                break;
            const float y = ax.centsToY(cit->cents + offC);
            if (!open)
                into.startNewSubPath(x, y);
            else
                into.lineTo(x, y);
            open = true;
            lastX = x;
        }
    };
    for (; nit != view.notes.end() && nit->range.start <= v1; ++nit)
    {
        const size_t ni = static_cast<size_t>(nit - view.notes.begin());
        const float offC = (drag_.note == static_cast<int>(ni)) ? drag_.baseOffset + drag_.deltaCents : t.editedCentsOffset(nit->range);
        trace(path, nit->range, offC);
        if (offC != 0.0f)
            trace(sung, nit->range, 0.0f);
    }
    if (!sung.isEmpty())
    {
        juce::Path dashed;
        const float dashes[] = {5.0f, 4.0f};
        juce::PathStrokeType(1.2f).createDashedStroke(dashed, sung, dashes, 2);
        g.setColour(Theme::textDim);
        g.fillPath(dashed);
    }
    g.setColour(Theme::ok);
    g.strokePath(path, juce::PathStrokeType(2.0f));
}

void PianoRoll::paint(juce::Graphics& g)
{
    const PitchAxis ax = axis(); // the scale's rows cover the whole component
    paintScale(g, ax);
    const TimeAxis tm = ws_.timeMap();

    const TrackModel* focus = ws_.find(ws_.focusedTrack());
    if (focus == nullptr)
        return;

    g.saveState();
    g.reduceClipRegion(Workspace::kGutter, 0, std::max(0, getWidth() - Workspace::kGutter), getHeight());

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
                paintBlob(g, blobGeometry(*it, s->editedCentsOffset(it->range), tm, off, ax, s->view->refRms), nullptr, it->range,
                          s->colour, true, false, false);
        }

    if (!focus->view)
    {
        using S = plugin::AnalysisState;
        juce::String msg = focus->snap.state == S::Failed ? "Analysis failed for this track" : "Notes appear here as soon as analysis finishes";
        if (focus->snap.state == S::Reading || focus->snap.state == S::Analysing)
            msg = "Analysing " + juce::String(juce::roundToInt(focus->snap.progress * 100.0f)) + "%";
        g.setColour(Theme::textDim);
        g.setFont(Theme::din(13.0f));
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
            // where the note was sung: a faint outline under the moved blob
            const auto orig = blobGeometry(*it, 0.0f, tm, off, ax, view.refRms);
            paintBlob(g, orig, view.original.get(), it->range, Theme::textDim, true, false, false);
        }
        const bool selected = ws_.selectedNote().has_value() && *ws_.selectedNote() == it->range;
        paintBlob(g, blobGeometry(*it, offC, tm, off, ax, view.refRms), view.original.get(), it->range, Theme::noteBody, false, selected,
                  offC != 0.0f);
    }
    if (ws_.prefs().showPitchCurves)
        paintCurves(g, *focus, ax, tm);

    const auto& tl = ws_.timeline();
    if (tl.cursor >= tl.viewStart && tl.cursor <= tl.viewEnd)
    {
        g.setColour(Theme::text.withAlpha(0.85f));
        g.fillRect(static_cast<float>(tm.sampleToX(tl.cursor)) - 0.7f, 0.0f, 1.4f, static_cast<float>(getHeight()));
    }
    g.restoreState();
}
} // namespace hvda::ui
