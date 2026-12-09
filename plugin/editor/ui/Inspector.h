#pragma once

#include "FlatButton.h"

namespace hvda::ui
{
class Workspace;

/// The right-hand control panel: the selected note's pitch offset (a knob in cents with a value window,
/// one undo step per change, with Reset) and what the analysis knows about the note.
class Inspector : public juce::Component
{
public:
    explicit Inspector(Workspace& w);
    void paint(juce::Graphics& g) override;
    void resized() override;
    void refreshState();

private:
    Workspace& ws_;
    juce::Slider offset_{juce::Slider::RotaryVerticalDrag, juce::Slider::TextBoxBelow};
    FlatButton reset_{"Reset pitch"};
    juce::SharedResourcePointer<Skin> skin_;
    juce::Rectangle<int> header_, knobLabels_, valueWindow_, details_;
    bool updating_ = false;
    bool haveNote_ = false;
};
} // namespace hvda::ui
