#pragma once

#include "FlatButton.h"

namespace hvda::ui
{
class Workspace;

/// Pitch-mode side panel: the selected note's pitch, timing and level, and its pitch offset (a slider in
/// cents, one undo step per change, with Reset).
class Inspector : public juce::Component
{
public:
    explicit Inspector(Workspace& w);
    void paint(juce::Graphics& g) override;
    void resized() override;
    void refreshState();

private:
    Workspace& ws_;
    juce::Slider offset_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    FlatButton reset_{"Reset pitch"};
    bool updating_ = false;
    bool haveNote_ = false;
};
} // namespace hvda::ui
