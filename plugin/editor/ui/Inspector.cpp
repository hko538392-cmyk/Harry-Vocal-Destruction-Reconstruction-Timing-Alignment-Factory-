#include "Inspector.h"

#include "Workspace.h"

#include <cmath>
#include <tuple>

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
    addChildComponent(tabNote_);
    addChildComponent(tabLead_);
    addChildComponent(align_);
    addChildComponent(make_);
    addChildComponent(tight_);
    addChildComponent(feel_);
    tabNote_.onClick = [this] { setPage(Page::Note); };
    tabLead_.onClick = [this] { setPage(Page::Lead); };
    tabNote_.setTooltip("The selected note");
    tabLead_.setTooltip("Which vocal leads, and how the others are lined up to it");
    tight_.setName("tightness");
    feel_.setName("feel");
    for (auto* s : {&tight_, &feel_})
    {
        s->setRange(0.0, 1.0, 0.01);
        s->setScrollWheelEnabled(true);
    }
    tight_.setDoubleClickReturnValue(true, 0.85);
    feel_.setDoubleClickReturnValue(true, 0.35);
    tight_.setValue(0.85, juce::dontSendNotification);
    feel_.setValue(0.35, juce::dontSendNotification);
    tight_.setTooltip("How far this vocal's timing moves toward the lead: 0 leaves it as sung, 100 puts it right on the lead");
    feel_.setTooltip("How much of this singer's own looseness is kept: 0 follows the lead's every move, 100 keeps the natural drift");
    tight_.onDragStart = [this] {
        sliderDragging_[0] = true;
        if (auto* b = ws_.backend())
            b->syncGesture(SyncControl::Tightness, true);
    };
    tight_.onDragEnd = [this] {
        sliderDragging_[0] = false;
        if (auto* b = ws_.backend())
            b->syncGesture(SyncControl::Tightness, false);
    };
    feel_.onDragStart = [this] {
        sliderDragging_[1] = true;
        if (auto* b = ws_.backend())
            b->syncGesture(SyncControl::Feel, true);
    };
    feel_.onDragEnd = [this] {
        sliderDragging_[1] = false;
        if (auto* b = ws_.backend())
            b->syncGesture(SyncControl::Feel, false);
    };
    tight_.onValueChange = [this] { sliderMoved(tight_, SyncControl::Tightness); };
    feel_.onValueChange = [this] { sliderMoved(feel_, SyncControl::Feel); };
    align_.setTooltip("Line this vocal up with the lead. Off leaves it exactly as recorded.");
    align_.onClick = [this] {
        if (auto* b = ws_.backend())
        {
            const bool next = !sync_.enabled;
            b->syncGesture(SyncControl::Align, true);
            b->setSyncValue(SyncControl::Align, next ? 1.0 : 0.0);
            b->syncGesture(SyncControl::Align, false);
            sync_.enabled = next;
            align_.setToggleState(next, juce::dontSendNotification);
            ws_.refresh();
        }
    };
    make_.onClick = [this] {
        if (auto* b = ws_.backend())
        {
            if (sync_.leadIsManual)
                b->useAutoLead();
            else
                b->makeLead();
            ws_.refresh();
        }
    };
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

void Inspector::sliderMoved(juce::Slider& s, SyncControl c)
{
    if (updating_)
        return;
    auto* b = ws_.backend();
    if (b == nullptr)
        return;
    // Inside a drag gesture (a drag, or JUCE's double-click reset, which is wrapped in one) the host already has
    // a begin/end around this value. Typed, wheel or programmatic changes get their own.
    const bool alone = !sliderDragging_[c == SyncControl::Tightness ? 0 : 1];
    if (alone)
        b->syncGesture(c, true);
    b->setSyncValue(c, s.getValue());
    if (alone)
        b->syncGesture(c, false);
    if (c == SyncControl::Tightness)
        sync_.tightness = s.getValue();
    else
        sync_.feel = s.getValue();
    repaint();
}

void Inspector::setPage(Page p)
{
    if (p == Page::Lead && !syncAvailable_)
        p = Page::Note;
    page_ = p;
    updateVisibility();
    repaint();
}

void Inspector::updateVisibility()
{
    const bool note = page_ == Page::Note, lead = page_ == Page::Lead && syncAvailable_;
    tabNote_.setVisible(syncAvailable_);
    tabLead_.setVisible(syncAvailable_);
    tabNote_.setToggleState(note, juce::dontSendNotification);
    tabLead_.setToggleState(lead, juce::dontSendNotification);
    offset_.setVisible(note);
    reset_.setVisible(note);
    align_.setVisible(lead);
    make_.setVisible(lead);
    tight_.setVisible(lead);
    feel_.setVisible(lead);
}

void Inspector::refreshState()
{
    {
        auto* b = ws_.backend();
        const bool avail = b != nullptr && b->syncAvailable();
        const bool changedAvail = avail != syncAvailable_;
        syncAvailable_ = avail;
        if (!avail && page_ == Page::Lead)
            page_ = Page::Note;
        sync_ = avail ? b->syncView() : SyncView{};
        if (avail)
        {
            updating_ = true;
            if (!tight_.isMouseButtonDown())
                tight_.setValue(sync_.tightness, juce::dontSendNotification);
            if (!feel_.isMouseButtonDown())
                feel_.setValue(sync_.feel, juce::dontSendNotification);
            updating_ = false;
            align_.setToggleState(sync_.enabled, juce::dontSendNotification);
            make_.setButtonText(sync_.leadIsManual ? "Use auto lead" : "Make lead");
            make_.setEnabled(sync_.leadIsManual || sync_.canMakeLead);
            make_.setTooltip(sync_.leadIsManual ? "Hand the choice back: the lead is picked automatically again"
                                                : "Make this vocal the lead; the other vocals line up to it. Kept with the project.");
        }
        if (changedAvail)
            resized();
        updateVisibility();
    }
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
    auto r = getLocalBounds();
    header_ = r.removeFromTop(32);
    tabNote_.setBounds(header_.getX() + 4, header_.getY(), 62, header_.getHeight());
    tabLead_.setBounds(header_.getX() + 68, header_.getY(), 62, header_.getHeight());
    layoutNote(r);
    layoutLead(r);
}

void Inspector::layoutLead(juce::Rectangle<int> r)
{
    constexpr int kRow = 30, kButton = 34, kLabel = 18, kSlider = 24;
    const int fixed = kRow + kButton + 2 * (kLabel + kSlider) + kButton;
    const int minWell = 64;
    int gap = 10;
    while (gap > 3 && r.getHeight() - fixed - 4 * gap < minWell)
        --gap;
    r.removeFromTop(gap);
    leadRow_ = r.removeFromTop(kRow);
    r.removeFromTop(gap / 2);
    align_.setBounds(r.removeFromTop(kButton).expanded(1, 0));
    r.removeFromTop(gap);
    tightLabel_ = r.removeFromTop(kLabel).reduced(4, 0);
    tight_.setBounds(r.removeFromTop(kSlider).reduced(2, 0));
    r.removeFromTop(gap / 2);
    feelLabel_ = r.removeFromTop(kLabel).reduced(4, 0);
    feel_.setBounds(r.removeFromTop(kSlider).reduced(2, 0));
    r.removeFromTop(gap);
    make_.setBounds(r.removeFromTop(kButton).expanded(1, 0));
    r.removeFromTop(gap);
    statusWell_ = r.reduced(2, 0);
}

void Inspector::layoutNote(juce::Rectangle<int> r)
{
    constexpr int kLabels = 18, kValue = 46, kDetails = 118;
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
    if (page_ == Page::Lead && syncAvailable_)
        paintLead(g);
    else
        paintNote(g);
}

Inspector::StatusLayout Inspector::layoutStatus(int w, int h) const
{
    StatusLayout out;
    const juce::String text = sync_.line;
    for (const float size : {12.5f, 12.0f, 11.0f, 10.0f})
    {
        juce::AttributedString as;
        as.setJustification(juce::Justification::topLeft);
        as.append(text, Theme::din(size), sync_.failed ? Theme::warn : Theme::text);
        out.layout = juce::TextLayout();
        out.layout.createLayout(as, static_cast<float>(std::max(1, w)));
        out.fontSize = size;
        out.fits = out.layout.getHeight() <= static_cast<float>(h);
        if (out.fits)
            break;
    }
    return out;
}

bool Inspector::syncTextFits() const
{
    const auto inner = statusWell_.reduced(12, 8);
    return layoutStatus(inner.getWidth(), inner.getHeight()).fits;
}

void Inspector::paintLead(juce::Graphics& g)
{
    Skin::drawSliced(g, skin_->well, statusWell_);

    // Who leads
    g.setFont(Theme::din(11.0f));
    g.setColour(Theme::textFaint);
    g.drawText("LEAD", leadRow_.withTrimmedLeft(8), juce::Justification::centredLeft, false);
    juce::String who;
    if (sync_.isLead)
        who = "this track";
    else if (sync_.leadName.isNotEmpty())
        who = sync_.leadName;
    else
        who = "none yet";
    if (sync_.leadIsManual)
        who << "  (chosen)";
    g.setColour(sync_.isLead ? Theme::accent : Theme::readout);
    g.setFont(Theme::mono(13.0f));
    g.drawText(who, leadRow_.withTrimmedLeft(52).withTrimmedRight(6), juce::Justification::centredRight, true);

    const auto percent = [](double v) { return juce::String(juce::roundToInt(v * 100.0)) + " %"; };
    const bool live = sync_.enabled && !sync_.isLead;
    for (const auto& row : {std::make_tuple(tightLabel_, "TIGHTNESS", sync_.tightness), std::make_tuple(feelLabel_, "FEEL", sync_.feel)})
    {
        g.setFont(Theme::din(11.0f));
        g.setColour(live ? Theme::textDim : Theme::textFaint);
        g.drawText(std::get<1>(row), std::get<0>(row), juce::Justification::centredLeft, false);
        g.setFont(Theme::mono(12.0f));
        g.setColour(live ? Theme::readout : Theme::textFaint);
        g.drawText(percent(std::get<2>(row)), std::get<0>(row), juce::Justification::centredRight, false);
    }

    const auto inner = statusWell_.reduced(12, 8);
    const auto st = layoutStatus(inner.getWidth(), inner.getHeight());
    st.layout.draw(g, inner.toFloat());
}

void Inspector::paintNote(juce::Graphics& g)
{
    const TrackModel* t = nullptr;
    const NoteView* n = selectedNoteView(ws_, t);

    if (!syncAvailable_)
    {
        g.setColour(Theme::text);
        g.setFont(Theme::display(25.0f));
        g.drawText("NOTE", header_.withTrimmedLeft(8), juce::Justification::centredLeft, false);
    }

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
