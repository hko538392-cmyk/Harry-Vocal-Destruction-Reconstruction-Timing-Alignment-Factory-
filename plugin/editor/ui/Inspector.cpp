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
    offset_.textFromValueFunction = [](double v) { return (v > 0.5 ? "+" : "") + juce::String(juce::roundToInt(v)) + " c"; };
    offset_.valueFromTextFunction = [](const juce::String& t) { return t.retainCharacters("+-0123456789.").getDoubleValue(); };
    offset_.updateText();
    offset_.setRotaryParameters(juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
    offset_.setMouseDragSensitivity(800); // 3 cents per pixel; Cmd-drag is finer
    offset_.setTooltip("Pitch offset of the selected note. Drag, type a value, or double-click to reset.");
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
    constexpr int kLabels = 18, kValue = 46, kDetails = 118;
    auto r = getLocalBounds();
    header_ = r.removeFromTop(32);
    const int fixed = kLabels + kValue + 8 + 34 + 10 + kDetails;
    const int knob = juce::jlimit(120, 204, r.getHeight() - fixed);
    const int spare = std::max(0, r.getHeight() - fixed - knob);
    r.removeFromTop(std::min(24, spare / 4));
    auto knobArea = r.removeFromTop(knob);
    knobLabels_ = r.removeFromTop(kLabels);
    valueWindow_ = r.removeFromTop(kValue).reduced(2, 0);
    // the slider owns the knob and, below it, the value window
    offset_.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 150, kValue - 8);
    offset_.setBounds(knobArea.getX(), knobArea.getY(), knobArea.getWidth(), knob + kLabels + kValue - 4);
    r.removeFromTop(8);
    reset_.setBounds(r.removeFromTop(34).expanded(1, 0));
    r.removeFromTop(10 + std::min(24, spare / 4));
    details_ = r.removeFromTop(std::min(kDetails, r.getHeight())).reduced(2, 0);
}

void Inspector::paint(juce::Graphics& g)
{
    const TrackModel* t = nullptr;
    const NoteView* n = selectedNoteView(ws_, t);

    g.setColour(Theme::text);
    g.setFont(Theme::display(25.0f));
    g.drawText("NOTE", header_.withTrimmedLeft(8), juce::Justification::centredLeft, false);

    Skin::drawSliced(g, skin_->well, valueWindow_);
    Skin::drawSliced(g, skin_->well, details_);

    g.setFont(Theme::din(11.0f));
    g.setColour(Theme::textDim);
    g.drawText("LOWER", knobLabels_.withTrimmedLeft(8), juce::Justification::centredLeft, false);
    g.drawText("HIGHER", knobLabels_.withTrimmedRight(8), juce::Justification::centredRight, false);
    g.setColour(Theme::textFaint);
    g.drawText("PITCH OFFSET", knobLabels_, juce::Justification::centred, false);

    auto body = details_.reduced(12, 8);
    if (n == nullptr)
    {
        g.setColour(Theme::textDim);
        g.setFont(Theme::din(12.0f));
        g.drawFittedText("Click a note to see it here. Drag it up or down to change its pitch.", body, juce::Justification::centred, 4);
        return;
    }
    const double sr = t->snap.sampleRate;
    const float offsetC = t->editedCentsOffset(n->range);
    const float db = 20.0f * std::log10(std::max(n->rms, 1e-6f));

    g.setColour(Theme::readout);
    g.setFont(Theme::mono(15.0f));
    g.drawText(Theme::noteNameWithCents(n->centreCents + offsetC), header_.withTrimmedRight(6), juce::Justification::centredRight, false);

    const int rowH = body.getHeight() / 5;
    auto row = [&](const juce::String& k, const juce::String& v) {
        auto line = body.removeFromTop(rowH);
        g.setColour(Theme::textFaint);
        g.setFont(Theme::din(11.0f));
        g.drawText(k, line.removeFromLeft(66), juce::Justification::centredLeft, false);
        g.setColour(Theme::text);
        g.setFont(Theme::mono(11.0f));
        g.drawText(v, line, juce::Justification::centredRight, true);
    };
    row("SUNG", Theme::noteNameWithCents(n->centreCents));
    row("START", juce::String(static_cast<double>(n->range.start) / sr, 3) + " s");
    row("LENGTH", juce::String(static_cast<double>(n->range.end - n->range.start) / sr * 1000.0, 0) + " ms");
    row("LEVEL", juce::String(db, 1) + " dBFS");
    row("TRACK", t->snap.name);
}
} // namespace hvda::ui
