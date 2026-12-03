#include "Inspector.h"

#include "Workspace.h"

#include <cmath>

namespace hvda::ui
{
namespace
{
const NoteView* selectedNoteView(const Workspace& ws, const TrackModel*& track)
{
    track = ws.find(ws.focusedTrack());
    if (track == nullptr || !track->view || !ws.selectedNote())
        return nullptr;
    for (const auto& n : track->view->notes)
        if (n.range == *ws.selectedNote())
            return &n;
    return nullptr;
}
} // namespace

Inspector::Inspector(Workspace& w) : ws_(w)
{
    addAndMakeVisible(offset_);
    addAndMakeVisible(reset_);
    offset_.setRange(-1200.0, 1200.0, 1.0);
    offset_.setDoubleClickReturnValue(true, 0.0);
    offset_.setNumDecimalPlacesToDisplay(0);
    offset_.setTextValueSuffix(" c");
    offset_.setColour(juce::Slider::trackColourId, Theme::accent);
    offset_.setColour(juce::Slider::thumbColourId, Theme::text);
    offset_.setColour(juce::Slider::backgroundColourId, Theme::hairline);
    offset_.setColour(juce::Slider::textBoxTextColourId, Theme::text);
    offset_.setColour(juce::Slider::textBoxBackgroundColourId, Theme::panelRaised);
    offset_.setColour(juce::Slider::textBoxOutlineColourId, Theme::hairline);
    // One undo step per gesture: a drag commits on release, typed / wheel changes commit immediately.
    offset_.onDragEnd = [this] {
        const TrackModel* t = nullptr;
        if (const NoteView* n = selectedNoteView(ws_, t))
            ws_.setNotePitchOffset(t->snap.id, n->range, static_cast<float>(offset_.getValue()));
    };
    offset_.onValueChange = [this] {
        if (updating_ || offset_.isMouseButtonDown())
            return;
        const TrackModel* t = nullptr;
        if (const NoteView* n = selectedNoteView(ws_, t))
            ws_.setNotePitchOffset(t->snap.id, n->range, static_cast<float>(offset_.getValue()));
    };
    reset_.onClick = [this] {
        const TrackModel* t = nullptr;
        if (const NoteView* n = selectedNoteView(ws_, t))
            if (t->editedCentsOffset(n->range) != 0.0f)
                ws_.setNotePitchOffset(t->snap.id, n->range, 0.0f);
    };
    setOpaque(true);
}

void Inspector::refreshState()
{
    const TrackModel* t = nullptr;
    const NoteView* n = selectedNoteView(ws_, t);
    haveNote_ = n != nullptr;
    offset_.setEnabled(haveNote_);
    reset_.setEnabled(haveNote_ && t->editedCentsOffset(n->range) != 0.0f);
    if (haveNote_ && !offset_.isMouseButtonDown())
    {
        updating_ = true;
        offset_.setValue(static_cast<double>(t->editedCentsOffset(n->range)), juce::dontSendNotification);
        updating_ = false;
    }
    repaint();
}

void Inspector::resized()
{
    auto r = getLocalBounds().reduced(14, 0);
    offset_.setBounds(r.getX(), 190, r.getWidth(), 24);
    reset_.setBounds(r.getX(), 226, r.getWidth(), 26);
}

void Inspector::paint(juce::Graphics& g)
{
    g.fillAll(Theme::panel);
    g.setColour(Theme::hairline);
    g.drawVerticalLine(0, 0.0f, static_cast<float>(getHeight()));

    g.setColour(Theme::textDim);
    g.setFont(Theme::font(Theme::FontRole::Label));
    g.drawText("NOTE", 14, 14, getWidth() - 28, 14, juce::Justification::centredLeft, false);

    g.setColour(Theme::textDim);
    g.setFont(Theme::font(Theme::FontRole::Label));
    g.drawText("PITCH OFFSET", 14, 170, getWidth() - 28, 14, juce::Justification::centredLeft, false);

    const TrackModel* t = nullptr;
    const NoteView* n = selectedNoteView(ws_, t);
    if (n == nullptr)
    {
        g.setColour(Theme::textFaint);
        g.setFont(Theme::font(Theme::FontRole::Body));
        g.drawFittedText("Click a note blob to see it here. Drag it up or down to change its pitch.", 14, 36, getWidth() - 28, 60,
                         juce::Justification::topLeft, 3);
        return;
    }
    const double sr = t->snap.sampleRate;
    const float offsetC = t->editedCentsOffset(n->range);
    const float db = 20.0f * std::log10(std::max(n->rms, 1e-6f));

    g.setColour(t->colour);
    g.setFont(Theme::font(Theme::FontRole::Title));
    g.drawText(Theme::noteNameWithCents(n->centreCents + offsetC), 14, 34, getWidth() - 28, 24, juce::Justification::centredLeft, false);

    auto row = [&](int y, const juce::String& k, const juce::String& v) {
        g.setColour(Theme::textDim);
        g.setFont(Theme::font(Theme::FontRole::Small));
        g.drawText(k, 14, y, 90, 16, juce::Justification::centredLeft, false);
        g.setColour(Theme::text);
        g.setFont(Theme::font(Theme::FontRole::Mono));
        g.drawText(v, 100, y, getWidth() - 114, 16, juce::Justification::centredRight, false);
    };
    row(68, "Analysed", Theme::noteNameWithCents(n->centreCents));
    row(88, "Start", juce::String(static_cast<double>(n->range.start) / sr, 3) + " s");
    row(108, "Length", juce::String(static_cast<double>(n->range.end - n->range.start) / sr * 1000.0, 0) + " ms");
    row(128, "Level", juce::String(db, 1) + " dBFS");
    row(148, "Track", t->snap.name);
}
} // namespace hvda::ui
